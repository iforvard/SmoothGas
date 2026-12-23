#include "trainer_menu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "config.h"
#include "gas_logic.h"
#include "imgui.h"
#include "input_hook.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd,
    UINT msg,
    WPARAM wParam,
    LPARAM lParam
);

namespace SmoothGas::TrainerMenu {
namespace {

enum class KeyBindTarget : int {
    None = 0,
    PrimaryGas = 1,
    SecondaryGas = 2,
    Brake = 3,
    EmergencyDisengage = 4
};

constexpr std::array<uint32_t, 12> kFunctionKeyCodes = {
    VK_F1, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6,
    VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_F12
};

constexpr const char* kFunctionKeyLabels[12] = {
    "F1 (0x70)", "F2 (0x71)", "F3 (0x72)", "F4 (0x73)",
    "F5 (0x74)", "F6 (0x75)", "F7 (0x76)", "F8 (0x77)",
    "F9 (0x78)", "F10 (0x79)", "F11 (0x7A)", "F12 (0x7B)"
};

// Unified palette matching specification Section 5.1.
constexpr ImVec4 kColorGas(0.180f, 0.627f, 0.263f, 1.0f);     // #2EA043
constexpr ImVec4 kColorCoast(0.329f, 0.365f, 0.408f, 1.0f);   // #545D68
constexpr ImVec4 kColorLock(0.220f, 0.545f, 0.992f, 1.0f);    // #388BFD
constexpr ImVec4 kColorPreset(0.941f, 0.533f, 0.243f, 1.0f);  // #F0883E
constexpr ImVec4 kColorDanger(0.812f, 0.133f, 0.180f, 1.0f);  // #CF222E
constexpr ImVec4 kColorIdle(0.45f, 0.48f, 0.52f, 1.0f);

constexpr float kGasOutputRange = 255.0f;
constexpr float kAccelerationTimeMinSeconds = 0.3f;
constexpr float kAccelerationTimeMaxSeconds = 5.0f;
constexpr float kCoastReleaseTimeMinSeconds = 0.55f;
constexpr float kCoastReleaseTimeMaxSeconds = 10.0f;
constexpr float kLinearReleaseTimeMinSeconds = 0.15f;
constexpr float kLinearReleaseTimeMaxSeconds = 2.5f;

float TimeForFullScale(float unitsPerSecond) {
    return kGasOutputRange / std::max(unitsPerSecond, 1.0f);
}

float SpeedForFullScale(float seconds) {
    return kGasOutputRange / std::max(seconds, 0.01f);
}

std::mutex g_mutex;
LogCallback g_logger;
HWND g_gameWindow = nullptr;
WNDPROC g_origWndProc = nullptr;

std::atomic<bool> g_menuOpen{false};
std::atomic<int> g_activeKeyBind{static_cast<int>(KeyBindTarget::None)};

std::string g_statusMessage;
std::chrono::steady_clock::time_point g_statusExpireTime{};

char g_presetCsvBuffer[128] = "64,128,192,255";
bool g_presetCsvDirty = true;

void LogMsg(const char* level, const std::string& message) {
    LogCallback cb;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        cb = g_logger;
    }
    if (cb) {
        cb(level, message);
    }
}

void SetStatusMessage(const std::string& msg, int durationSeconds = 3) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_statusMessage = msg;
    g_statusExpireTime = std::chrono::steady_clock::now() + std::chrono::seconds(durationSeconds);
}

std::string GetActiveStatusMessage() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_statusMessage.empty()) {
        return {};
    }
    if (std::chrono::steady_clock::now() >= g_statusExpireTime) {
        g_statusMessage.clear();
        return {};
    }
    return g_statusMessage;
}

std::string FormatPresetCsv(const std::vector<uint8_t>& levels) {
    std::ostringstream oss;
    for (std::size_t i = 0; i < levels.size(); ++i) {
        if (i > 0) {
            oss << ',';
        }
        oss << static_cast<int>(levels[i]);
    }
    return oss.str();
}

void SyncCsvBuffer(const std::vector<uint8_t>& levels) {
    const std::string csv = FormatPresetCsv(levels);
    std::snprintf(g_presetCsvBuffer, sizeof(g_presetCsvBuffer), "%s", csv.c_str());
    g_presetCsvDirty = false;
}

std::vector<uint8_t> ParseCsvLevels(const char* text) {
    std::vector<uint8_t> parsed;
    if (!text) {
        return parsed;
    }
    std::string_view remaining(text);
    while (!remaining.empty()) {
        const std::size_t comma = remaining.find(',');
        std::string_view token = remaining.substr(0, comma);
        while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) {
            token.remove_prefix(1);
        }
        while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) {
            token.remove_suffix(1);
        }
        if (!token.empty()) {
            const std::string tokenStr(token);
            char* end = nullptr;
            errno = 0;
            const long val = std::strtol(tokenStr.c_str(), &end, 0);
            if (errno != ERANGE && end != tokenStr.c_str() && *end == '\0') {
                parsed.push_back(static_cast<uint8_t>(std::clamp(val, 1L, 255L)));
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        remaining.remove_prefix(comma + 1);
    }
    if (parsed.size() > 8) {
        parsed.resize(8);
    }
    return parsed;
}

bool IsBlockedMouseMessage(UINT msg) noexcept {
    switch (msg) {
        case WM_MOUSEMOVE:
        case WM_NCMOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_INPUT:
            return true;
        default:
            return false;
    }
}

bool IsBlockedKeyboardMessage(UINT msg) noexcept {
    switch (msg) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_UNICHAR:
            return true;
        default:
            return false;
    }
}

void ApplyCapturedKey(KeyBindTarget target, uint32_t vk) {
    ConfigManager::Instance().Update([&](ConfigData& cfg) {
        switch (target) {
            case KeyBindTarget::PrimaryGas:
                cfg.gasKeyVirtualCode = vk;
                break;
            case KeyBindTarget::SecondaryGas:
                cfg.secondaryGasKeyVirtualCode = vk;
                break;
            case KeyBindTarget::Brake:
                cfg.brakeKeyVirtualCode = vk;
                break;
            case KeyBindTarget::EmergencyDisengage:
                cfg.emergencyDisengageKey = vk;
                break;
            case KeyBindTarget::None:
            default:
                break;
        }
    });

    const std::string keyLabel = FormatVirtualKeyName(vk);
    LogMsg("INFO", "Updated key binding to " + keyLabel + ".");
    SetStatusMessage("Key bound: " + keyLabel);
}

void RenderKeyPickerRow(
    const char* label,
    KeyBindTarget target,
    uint32_t currentVk,
    bool allowClear,
    const char* tooltip
) {
    const bool isWaiting =
        (g_activeKeyBind.load(std::memory_order_acquire) == static_cast<int>(target));

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (tooltip != nullptr && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
    }

    ImGui::SameLine(200.0f);

    std::string btnText;
    if (isWaiting) {
        btnText = "Press any key... (ESC cancels)";
    } else {
        btnText = FormatVirtualKeyName(currentVk);
    }
    btnText += "##bind_";
    btnText += std::to_string(static_cast<int>(target));

    if (isWaiting) {
        ImGui::PushStyleColor(ImGuiCol_Button, kColorLock);
    }
    if (ImGui::Button(btnText.c_str(), ImVec2(210.0f, 0.0f))) {
        if (isWaiting) {
            g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
        } else {
            g_activeKeyBind.store(static_cast<int>(target), std::memory_order_release);
        }
    }
    if (isWaiting) {
        ImGui::PopStyleColor();
    }

    if (allowClear) {
        ImGui::SameLine();
        std::string clearId = "Clear##clr_" + std::to_string(static_cast<int>(target));
        if (ImGui::Button(clearId.c_str())) {
            g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
            ApplyCapturedKey(target, 0x00);
        }
    }
}

void RenderTelemetryHeader() {
    const GasTelemetry tel = InputHook::GetStateMachine().GetTelemetry();
    const float pct = (static_cast<float>(tel.outputGas) / 255.0f) * 100.0f;

    const char* badgeText = "IDLE";
    ImVec4 badgeColor = kColorIdle;
    std::string badgeStorage;

    if (tel.cruiseState == CruiseState::HoldLock) {
        badgeText = "LOCK";
        badgeColor = kColorLock;
    } else if (tel.cruiseState == CruiseState::TriplePreset) {
        badgeStorage = "PRESET [" + std::to_string(tel.activePresetIndex + 1) + "]";
        badgeText = badgeStorage.c_str();
        badgeColor = kColorPreset;
    } else if (tel.isCoasting) {
        badgeText = "COAST";
        badgeColor = kColorCoast;
    } else if (tel.outputGas > 0) {
        badgeText = "GAS";
        badgeColor = kColorGas;
    }

    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, badgeColor);
    char overlayBuf[64] = {};
    std::snprintf(
        overlayBuf,
        sizeof(overlayBuf),
        "%u / 255 (%.0f%%)",
        static_cast<unsigned>(tel.outputGas),
        static_cast<double>(pct)
    );
    ImGui::ProgressBar(static_cast<float>(tel.outputGas) / 255.0f, ImVec2(-120.0f, 0.0f), overlayBuf);
    ImGui::PopStyleColor();

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, badgeColor);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, badgeColor);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, badgeColor);
    ImGui::Button(badgeText, ImVec2(-1.0f, 0.0f));
    ImGui::PopStyleColor(3);

    const std::string status = GetActiveStatusMessage();
    if (!status.empty()) {
        ImGui::TextColored(kColorLock, "%s", status.c_str());
    }
}

LRESULT CALLBACK DetourWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    const ConfigData cfg = ConfigManager::Instance().GetSnapshot();

    // Hidden mode: the script must not touch anything except the menu toggle
    // hotkey (F8) and the trainer-menu input isolation while the menu is open.
    // Skip the focus-loss cruise reset and kill-switch hotkey entirely; no
    // other game input is intercepted.
    if (!cfg.interceptControl) {
        const bool isInitialKeyDown =
            (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && ((lParam & (1LL << 30)) == 0);

        // Toggle hotkey must work whether the menu is open or closed, so it is
        // checked before the menu isolation below (otherwise an open menu would
        // swallow F8 and the menu could never be closed).
        if (isInitialKeyDown) {
            const uint32_t vk = static_cast<uint32_t>(wParam) & 0xFFu;
            if (vk == cfg.toggleMenuKey && cfg.toggleMenuKey != 0) {
                SetMenuOpen(!g_menuOpen.load(std::memory_order_acquire));
                return TRUE;
            }
        }

        // Menu open: isolate ALL game input (mouse moves/clicks included, not
        // just key-downs) so the trainer UI stays usable and re-enableable.
        if (g_menuOpen.load(std::memory_order_acquire)) {
            if (ImGui::GetCurrentContext() != nullptr) {
                ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
                ImGuiIO& io = ImGui::GetIO();
                io.MouseDrawCursor = true;
                io.WantCaptureMouse = true;
                io.WantCaptureKeyboard = true;
            }
            if (IsBlockedMouseMessage(msg) || IsBlockedKeyboardMessage(msg)) {
                return TRUE;
            }
        }

        WNDPROC origHidden = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            origHidden = g_origWndProc;
        }
        if (origHidden != nullptr) {
            return CallWindowProcW(origHidden, hWnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    // Window focus-loss failsafe: cancel cruise control and zero throttle immediately.
    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)) {
        g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
        InputHook::NotifyFocusLost();
        LogMsg("INFO", "Focus lost detected. Cruise disengaged and throttle reset to 0.");
    }

    const bool isInitialKeyDown =
        (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && ((lParam & (1LL << 30)) == 0);

    if (isInitialKeyDown) {
        const uint32_t vk = static_cast<uint32_t>(wParam) & 0xFFu;

        // 1. Key-Picker capture mode takes priority while the menu is open.
        const auto bindTarget =
            static_cast<KeyBindTarget>(g_activeKeyBind.load(std::memory_order_acquire));
        if (g_menuOpen.load(std::memory_order_acquire) && bindTarget != KeyBindTarget::None) {
            if (vk == VK_ESCAPE) {
                g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
                SetStatusMessage("Key binding cancelled.");
            } else {
                g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
                ApplyCapturedKey(bindTarget, vk);
            }
            return TRUE;
        }

        // 2. Toggle menu hotkey (default VK_F8, configurable F1-F12).
        if (cfg.toggleMenuKey != 0 && vk == cfg.toggleMenuKey) {
            const bool nextOpen = !g_menuOpen.load(std::memory_order_acquire);
            SetMenuOpen(nextOpen);
            return TRUE;
        }

        // 3. Emergency disengage / kill-switch hotkey.
        if (cfg.emergencyDisengageKey != 0 && vk == cfg.emergencyDisengageKey) {
            InputHook::EmergencyReset();
            LogMsg("INFO", "Emergency disengage triggered via hotkey.");
            SetStatusMessage("Emergency disengage triggered.");
            if (g_menuOpen.load(std::memory_order_acquire)) {
                return TRUE;
            }
            // When menu is closed, allow the key (e.g. ESC) to continue to the game.
        }
    }

    // Input isolation when the trainer menu is open.
    if (g_menuOpen.load(std::memory_order_acquire)) {
        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
            ImGuiIO& io = ImGui::GetIO();
            io.MouseDrawCursor = true;
            io.WantCaptureMouse = true;
            io.WantCaptureKeyboard = true;
        }

        if (IsBlockedMouseMessage(msg) || IsBlockedKeyboardMessage(msg)) {
            return TRUE;
        }
    }

    WNDPROC orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        orig = g_origWndProc;
    }
    if (orig != nullptr) {
        return CallWindowProcW(orig, hWnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

}  // namespace

void Initialize(LogCallback logger) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_logger = std::move(logger);
    g_menuOpen.store(false, std::memory_order_release);
    g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
    g_presetCsvDirty = true;
    InputHook::SetMenuOpen(false);
}

bool AttachWindow(HWND gameWindow) {
    if (gameWindow == nullptr) {
        LogMsg("WARN", "Cannot attach WndProc hook: invalid game window handle.");
        return false;
    }

    DWORD error = ERROR_SUCCESS;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_gameWindow == gameWindow && g_origWndProc != nullptr) {
            return true;
        }

        SetLastError(0);
        const LONG_PTR previous = SetWindowLongPtrW(
            gameWindow,
            GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(&DetourWndProc)
        );
        error = GetLastError();
        if (previous != 0 || error == ERROR_SUCCESS) {
            g_gameWindow = gameWindow;
            g_origWndProc = reinterpret_cast<WNDPROC>(previous);
        }
    }

    if (error != ERROR_SUCCESS) {
        LogMsg("WARN", "SetWindowLongPtrW failed to subclass game window (error=" +
                           std::to_string(static_cast<unsigned long>(error)) + ").");
        return false;
    }

    LogMsg("INFO", "Game window WndProc subclassed for trainer menu and input isolation.");
    return true;
}

void Shutdown() {
    SetMenuOpen(false);
    g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);

    HWND hwnd = nullptr;
    WNDPROC orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        hwnd = g_gameWindow;
        orig = g_origWndProc;
        g_gameWindow = nullptr;
        g_origWndProc = nullptr;
    }

    if (hwnd != nullptr && orig != nullptr && IsWindow(hwnd)) {
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
        LogMsg("INFO", "Original game WndProc restored cleanly.");
    }
}

bool IsMenuOpen() noexcept {
    return g_menuOpen.load(std::memory_order_acquire);
}

void SetMenuOpen(bool open) noexcept {
    g_menuOpen.store(open, std::memory_order_release);
    InputHook::SetMenuOpen(open);
    if (!open) {
        g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
    }
}

std::string FormatVirtualKeyName(uint32_t vk) {
    vk &= 0xFFu;
    if (vk == 0) {
        return "Disabled (0x00)";
    }

    const char* name = nullptr;
    char singleChar[2] = {};
    char fKeyBuf[8] = {};
    char numBuf[16] = {};

    if (vk >= 'A' && vk <= 'Z') {
        singleChar[0] = static_cast<char>(vk);
        name = singleChar;
    } else if (vk >= '0' && vk <= '9') {
        singleChar[0] = static_cast<char>(vk);
        name = singleChar;
    } else if (vk >= VK_F1 && vk <= VK_F12) {
        std::snprintf(fKeyBuf, sizeof(fKeyBuf), "F%u", static_cast<unsigned>(vk - VK_F1 + 1));
        name = fKeyBuf;
    } else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        std::snprintf(numBuf, sizeof(numBuf), "Numpad %u", static_cast<unsigned>(vk - VK_NUMPAD0));
        name = numBuf;
    } else {
        switch (vk) {
            case VK_BACK: name = "Backspace"; break;
            case VK_TAB: name = "Tab"; break;
            case VK_RETURN: name = "Enter"; break;
            case VK_SHIFT: name = "Shift"; break;
            case VK_CONTROL: name = "Ctrl"; break;
            case VK_MENU: name = "Alt"; break;
            case VK_CAPITAL: name = "Caps Lock"; break;
            case VK_ESCAPE: name = "Esc"; break;
            case VK_SPACE: name = "Space"; break;
            case VK_PRIOR: name = "Page Up"; break;
            case VK_NEXT: name = "Page Down"; break;
            case VK_END: name = "End"; break;
            case VK_HOME: name = "Home"; break;
            case VK_LEFT: name = "Left Arrow"; break;
            case VK_UP: name = "Up Arrow"; break;
            case VK_RIGHT: name = "Right Arrow"; break;
            case VK_DOWN: name = "Down Arrow"; break;
            case VK_INSERT: name = "Insert"; break;
            case VK_DELETE: name = "Delete"; break;
            case VK_LSHIFT: name = "Left Shift"; break;
            case VK_RSHIFT: name = "Right Shift"; break;
            case VK_LCONTROL: name = "Left Ctrl"; break;
            case VK_RCONTROL: name = "Right Ctrl"; break;
            case VK_LMENU: name = "Left Alt"; break;
            case VK_RMENU: name = "Right Alt"; break;
            default: name = "Key"; break;
        }
    }

    char out[48] = {};
    std::snprintf(out, sizeof(out), "%s (0x%02X)", name, static_cast<unsigned>(vk));
    return std::string(out);
}

void Render() {
    ImGuiIO& io = ImGui::GetIO();
    const bool open = g_menuOpen.load(std::memory_order_acquire);
    io.MouseDrawCursor = open;

    if (!open) {
        return;
    }

    ConfigData cfg = ConfigManager::Instance().GetSnapshot();
    bool changed = false;

    if (g_presetCsvDirty) {
        SyncCsvBuffer(cfg.presetLevels);
    }

    ImGui::SetNextWindowSize(ImVec2(540.0f, 560.0f), ImGuiCond_FirstUseEver);
    bool windowOpen = open;
    if (!ImGui::Begin("SmoothGas - Throttle Controller", &windowOpen, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        if (!windowOpen) {
            SetMenuOpen(false);
        }
        return;
    }
    if (!windowOpen) {
        SetMenuOpen(false);
    }

    RenderTelemetryHeader();
    ImGui::Separator();

    if (ImGui::BeginTabBar("SmoothGasMenuTabs")) {
        // Tab 1: Throttle Mode, Input Binding, and Dynamics
        if (ImGui::BeginTabItem("Throttle & Input")) {
            ImGui::Spacing();
            ImGui::TextUnformatted("Operation Mode");
            const char* modeItems[] = {
                "Smooth throttle + gradual coast",
                "Smooth throttle + gradual release",
                "Direct throttle (no smoothing)"
            };
            int modeIdx = static_cast<int>(cfg.mode);
            if (ImGui::Combo("Mode##op_mode", &modeIdx, modeItems, IM_ARRAYSIZE(modeItems))) {
                cfg.mode = static_cast<OperationMode>(modeIdx);
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "Both smooth modes apply the same acceleration. Choose how quickly throttle falls after you release.\n"
                    "Direct throttle bypasses smoothing."
                );
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextUnformatted("Input Binding");

            if (ImGui::Checkbox("Intercept Control (hidden mode)", &cfg.interceptControl)) {
                changed = true;
                if (!cfg.interceptControl) {
                    InputHook::EmergencyReset();
                    SetStatusMessage("Hidden mode: raw input passthrough, HUD hidden. F8 still toggles this menu.");
                    LogMsg("INFO", "InterceptControl disabled; script hidden, throttle reset to 0.");
                } else {
                    SetStatusMessage("Control interception re-enabled.");
                    LogMsg("INFO", "InterceptControl re-enabled; throttle processing active.");
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "Off hides the script's presence: raw trigger passthrough (no control interception)\n"
                    "and no HUD overlay. The trainer menu still opens/closes with the toggle hotkey (F8)."
                );
            }

            int inputSrc = static_cast<int>(cfg.inputSource);
            if (ImGui::RadioButton("Gamepad RT Only", &inputSrc, 0)) {
                cfg.inputSource = InputSource::GamepadOnly;
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Keyboard Only", &inputSrc, 1)) {
                cfg.inputSource = InputSource::KeyboardOnly;
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Hybrid (Both)", &inputSrc, 2)) {
                cfg.inputSource = InputSource::Hybrid;
                changed = true;
            }

            ImGui::Spacing();
            RenderKeyPickerRow(
                "Primary Throttle Key",
                KeyBindTarget::PrimaryGas,
                cfg.gasKeyVirtualCode,
                false,
                "Primary keyboard accelerate key (default: W)."
            );
            RenderKeyPickerRow(
                "Secondary Throttle Key",
                KeyBindTarget::SecondaryGas,
                cfg.secondaryGasKeyVirtualCode,
                true,
                "Optional secondary keyboard accelerate key (default: Up Arrow)."
            );
            RenderKeyPickerRow(
                "Brake / Cancel Key",
                KeyBindTarget::Brake,
                cfg.brakeKeyVirtualCode,
                false,
                "Cancels active cruise control and zeroes throttle unconditionally (default: S)."
            );

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextUnformatted("Throttle response");
            float accelerationTime = std::clamp(
                TimeForFullScale(cfg.rampUpSpeed),
                kAccelerationTimeMinSeconds,
                kAccelerationTimeMaxSeconds);
            if (ImGui::SliderFloat(
                    "Acceleration time (0-100%)",
                    &accelerationTime,
                    kAccelerationTimeMinSeconds,
                    kAccelerationTimeMaxSeconds,
                    "%.1f s")) {
                cfg.rampUpSpeed = SpeedForFullScale(accelerationTime);
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Time from 0% to full throttle while the gas button is held.");
            }

            const bool coastMode = cfg.mode == OperationMode::CoastAndCatchUp;
            float releaseTime = TimeForFullScale(
                coastMode ? cfg.coastFallSpeed : cfg.releaseDropSpeed);
            const float minReleaseTime = coastMode
                ? kCoastReleaseTimeMinSeconds : kLinearReleaseTimeMinSeconds;
            const float maxReleaseTime = coastMode
                ? kCoastReleaseTimeMaxSeconds : kLinearReleaseTimeMaxSeconds;
            releaseTime = std::clamp(releaseTime, minReleaseTime, maxReleaseTime);
            if (ImGui::SliderFloat(
                    "Release time (100-0%)",
                    &releaseTime,
                    minReleaseTime,
                    maxReleaseTime,
                    "%.1f s")) {
                const float releaseSpeed = SpeedForFullScale(releaseTime);
                if (coastMode) {
                    cfg.coastFallSpeed = releaseSpeed;
                } else {
                    cfg.releaseDropSpeed = releaseSpeed;
                }
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "How long throttle takes to fall from 100% to 0% after release in the selected mode.");
            }

            ImGui::EndTabItem();
        }

        // Tab 2: Tap Gestures & Editable Cruise Presets
        if (ImGui::BeginTabItem("Gestures & Presets")) {
            ImGui::Spacing();
            if (ImGui::Checkbox("Enable Double-Tap", &cfg.doubleTapEnabled)) {
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::Checkbox("Enable Triple-Tap", &cfg.tripleTapEnabled)) {
                changed = true;
            }

            if (ImGui::DragInt("Double-Tap Window (ms)", &cfg.doubleTapWindowMs, 5.0f, 100, 600, "%d ms")) {
                changed = true;
            }
            if (ImGui::DragInt("Triple-Tap Window (ms)", &cfg.tripleTapWindowMs, 5.0f, 100, 600, "%d ms")) {
                changed = true;
            }
            if (ImGui::DragInt("Debounce Confirmation (ms)", &cfg.debounceConfirmationMs, 5.0f, 50, 600, "%d ms")) {
                changed = true;
            }
            if (ImGui::Checkbox("Cancel on Brake", &cfg.cancelOnBrake)) {
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Note: Top-Priority Brake Rule always disengages cruise unconditionally.");
            }

            const char* behaviorItems[] = {
                "Cycle Through List",
                "Fixed Slot (Preset 1)"
            };
            int behaviorIdx = static_cast<int>(cfg.tripleTapBehavior);
            if (ImGui::Combo("Triple-Tap Behavior", &behaviorIdx, behaviorItems, IM_ARRAYSIZE(behaviorItems))) {
                cfg.tripleTapBehavior = static_cast<TripleTapBehavior>(behaviorIdx);
                changed = true;
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextUnformatted("Preset Cruise Control Levels (1-255)");

            // Quick CSV editing box
            ImGui::InputText("Raw CSV", g_presetCsvBuffer, sizeof(g_presetCsvBuffer));
            ImGui::SameLine();
            if (ImGui::Button("Apply CSV")) {
                std::vector<uint8_t> parsed = ParseCsvLevels(g_presetCsvBuffer);
                if (!parsed.empty()) {
                    cfg.presetLevels = std::move(parsed);
                    changed = true;
                    g_presetCsvDirty = true;
                    SetStatusMessage("Updated preset levels from CSV.");
                } else {
                    SetStatusMessage("Invalid CSV preset list.");
                }
            }

            ImGui::Spacing();
            int indexToRemove = -1;
            for (std::size_t i = 0; i < cfg.presetLevels.size(); ++i) {
                int levelVal = static_cast<int>(cfg.presetLevels[i]);
                const float pct = (static_cast<float>(levelVal) / 255.0f) * 100.0f;

                char sliderLabel[64] = {};
                std::snprintf(
                    sliderLabel,
                    sizeof(sliderLabel),
                    "Preset %zu (%.0f%%)##preset_%zu",
                    i + 1,
                    static_cast<double>(pct),
                    i
                );

                ImGui::SetNextItemWidth(260.0f);
                if (ImGui::SliderInt(sliderLabel, &levelVal, 1, 255)) {
                    cfg.presetLevels[i] = static_cast<uint8_t>(std::clamp(levelVal, 1, 255));
                    changed = true;
                    g_presetCsvDirty = true;
                }

                if (cfg.presetLevels.size() > 1) {
                    ImGui::SameLine();
                    std::string rmId = "Remove##rm_preset_" + std::to_string(i);
                    if (ImGui::Button(rmId.c_str())) {
                        indexToRemove = static_cast<int>(i);
                    }
                }
            }

            if (indexToRemove >= 0 && static_cast<std::size_t>(indexToRemove) < cfg.presetLevels.size()) {
                cfg.presetLevels.erase(cfg.presetLevels.begin() + indexToRemove);
                changed = true;
                g_presetCsvDirty = true;
            }

            if (cfg.presetLevels.size() < 8) {
                if (ImGui::Button("Add Preset")) {
                    cfg.presetLevels.push_back(128);
                    changed = true;
                    g_presetCsvDirty = true;
                }
                ImGui::SameLine();
            }
            if (ImGui::Button("Reset Presets (25/50/75/100%)")) {
                cfg.presetLevels = {64, 128, 192, 255};
                changed = true;
                g_presetCsvDirty = true;
                SetStatusMessage("Presets reset to 64, 128, 192, 255.");
            }

            ImGui::EndTabItem();
        }

        // Tab 3: Overlay Settings & Hotkeys
        if (ImGui::BeginTabItem("Overlay & Hotkeys")) {
            ImGui::Spacing();
            ImGui::TextUnformatted("Overlay Settings");

            if (ImGui::Checkbox("Show Overlay", &cfg.showOverlay)) {
                changed = true;
            }

            const char* skinItems[] = {
                "Linear Bar",
                "Dial Gauge",
                "Rally Arc",
                "Minimal Badge"
            };
            int skinIdx = static_cast<int>(cfg.skin);
            if (ImGui::Combo("Skin", &skinIdx, skinItems, IM_ARRAYSIZE(skinItems))) {
                cfg.skin = static_cast<OverlaySkin>(skinIdx);
                changed = true;
            }

            float pos[2] = {cfg.positionX, cfg.positionY};
            if (ImGui::DragFloat2("Position (X, Y)", pos, 1.0f, 0.0f, 7680.0f, "%.1f")) {
                cfg.positionX = pos[0];
                cfg.positionY = pos[1];
                changed = true;
            }
            if (ImGui::SliderFloat("Scale", &cfg.scale, 0.5f, 2.0f, "%.2fx")) {
                changed = true;
            }
            if (ImGui::SliderFloat("Alpha", &cfg.alpha, 0.1f, 1.0f, "%.2f")) {
                changed = true;
            }

            int unitsIdx = static_cast<int>(cfg.units);
            ImGui::TextUnformatted("Units:");
            ImGui::SameLine();
            if (ImGui::RadioButton("0-255 (RAW)", &unitsIdx, 0)) {
                cfg.units = OverlayUnits::Raw;
                changed = true;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("0-100%", &unitsIdx, 1)) {
                cfg.units = OverlayUnits::Percentage;
                changed = true;
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextUnformatted("Hotkeys");

            int toggleIdx = 7;  // Default F8
            for (int i = 0; i < 12; ++i) {
                if (cfg.toggleMenuKey == kFunctionKeyCodes[i]) {
                    toggleIdx = i;
                    break;
                }
            }
            if (ImGui::Combo("Toggle Menu Key", &toggleIdx, kFunctionKeyLabels, 12)) {
                cfg.toggleMenuKey = kFunctionKeyCodes[toggleIdx];
                changed = true;
                SetStatusMessage("Menu toggle key set to " + FormatVirtualKeyName(cfg.toggleMenuKey));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Function row key (F1-F12) to open/close this trainer menu.");
            }

            RenderKeyPickerRow(
                "Kill-Switch Hotkey",
                KeyBindTarget::EmergencyDisengage,
                cfg.emergencyDisengageKey,
                true,
                "Emergency disengage hotkey to immediately cancel cruise and zero throttle."
            );

            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    if (ImGui::CollapsingHeader("Advanced input/output limits")) {
        if (ImGui::SliderInt("Controller trigger threshold", &cfg.triggerThreshold, 0, 254)) {
            changed = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Ignore controller trigger values below this point (0-254).");
        }

        int throttleLimitPercent = std::clamp(
            static_cast<int>(std::lround(
                static_cast<float>(cfg.maxGas) * 100.0f / kGasOutputRange)),
            1,
            100);
        if (ImGui::SliderInt("Maximum throttle", &throttleLimitPercent, 1, 100, "%d%%")) {
            cfg.maxGas = std::max(
                1,
                static_cast<int>(std::lround(
                    static_cast<float>(throttleLimitPercent) *
                    kGasOutputRange / 100.0f)));
            changed = true;
        }
    }

    if (changed) {
        ConfigManager::Instance().Update([&](ConfigData& target) {
            target = cfg;
        });
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // System buttons (always visible)
    if (ImGui::Button("Reset Throttle to 0")) {
        InputHook::EmergencyReset();
        SetStatusMessage("Throttle register reset to 0.");
        LogMsg("INFO", "Throttle register manually reset to 0.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Restore Defaults")) {
        ConfigManager::Instance().RestoreDefaults();
        g_presetCsvDirty = true;
        SetStatusMessage("Defaults restored (not yet saved to disk).");
        LogMsg("INFO", "Configuration restored to default values.");
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, kColorDanger);
    if (ImGui::Button("Emergency Disengage")) {
        InputHook::EmergencyReset();
        SetStatusMessage("Emergency disengage executed.");
        LogMsg("INFO", "Emergency disengage button pressed.");
    }
    ImGui::PopStyleColor();

    if (ImGui::Button("Save Config (SmoothGas.ini)", ImVec2(-1.0f, 0.0f))) {
        if (ConfigManager::Instance().SaveConfig()) {
            SetStatusMessage("Saved configuration to SmoothGas.ini.");
            LogMsg("INFO", "Configuration saved to SmoothGas.ini.");
        } else {
            const std::string err = ConfigManager::Instance().GetLastError();
            SetStatusMessage("Save failed: " + err);
            LogMsg("ERROR", "Failed to save SmoothGas.ini: " + err);
        }
    }

    ImGui::End();
}

}  // namespace SmoothGas::TrainerMenu
