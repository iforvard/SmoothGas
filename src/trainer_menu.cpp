#include "trainer_menu.h"

#include <xinput.h>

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
    // Key-down and character messages are blocked while the menu is open, but
    // key-UP messages pass through so the game's internal key state returns to
    // neutral (a release without a press is inert for the game).
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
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

// ---------------------------------------------------------------------------
// Keyboard / gamepad navigation layer
//
// Two input sources (keyboard arrow keys and XInput gamepad) feed ONE shared
// navigation code path. Each logical action (Up/Down/Left/Right/Activate/Back)
// is debounced: a fresh press fires exactly once, and a held input repeats
// after an initial delay and then at a fixed rate instead of every frame.
// ---------------------------------------------------------------------------

enum class NavAction : int {
    Up = 0,
    Down = 1,
    Left = 2,
    Right = 3,
    Activate = 4,
    Back = 5,
    Count = 6
};

struct NavFrame {
    bool pressed[static_cast<int>(NavAction::Count)] = {};
    bool repeat[static_cast<int>(NavAction::Count)] = {};
};

struct NavActionState {
    bool wasHeld = false;
    bool repeating = false;
    std::chrono::steady_clock::time_point lastFire{};
};

NavActionState g_navStates[static_cast<int>(NavAction::Count)];

// Focused-row highlight styling: brighter fill, thick light border, larger row.
constexpr ImVec4 kColorFocusBg(0.15f, 0.42f, 0.80f, 1.0f);
constexpr ImVec4 kColorFocusBgHover(0.22f, 0.52f, 0.92f, 1.0f);
constexpr ImVec4 kColorFocusBorder(0.85f, 0.92f, 1.0f, 1.0f);

constexpr float kRowHeightNormal = 34.0f;
constexpr float kRowHeightFocused = 44.0f;

// Scopes the focused-row highlight around one menu row (RAII, balanced pops).
class NavRowHighlight {
public:
    explicit NavRowHighlight(bool focused) : focused_(focused) {
        if (focused_) {
            ImGui::PushStyleColor(ImGuiCol_FrameBg, kColorFocusBg);
            ImGui::PushStyleColor(ImGuiCol_Button, kColorFocusBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColorFocusBgHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kColorFocusBgHover);
            ImGui::PushStyleColor(ImGuiCol_Border, kColorFocusBorder);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.5f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f, 8.0f));
        }
    }
    ~NavRowHighlight() {
        if (focused_) {
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(5);
        }
    }

private:
    bool focused_;
};

// Resolves XInputGetState dynamically (same DLL priority order as InputHook)
// so no static import or game offsets are introduced. Polling is only done
// while the menu is open, and gas logic is inert then, so menu navigation
// input can never leak into the game.
using FnXInputGetStateNav = DWORD(WINAPI*)(DWORD dwUserIndex, XINPUT_STATE* pState);

FnXInputGetStateNav ResolveXInputGetStateForNav() {
    static FnXInputGetStateNav cached = nullptr;
    if (cached != nullptr) {
        return cached;
    }
    static const wchar_t* dllNames[3] = {
        L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"
    };
    for (const wchar_t* name : dllNames) {
        HMODULE module = GetModuleHandleW(name);
        if (module == nullptr) {
            module = LoadLibraryW(name);
        }
        if (module == nullptr) {
            continue;
        }
        const FARPROC fn = GetProcAddress(module, "XInputGetState");
        if (fn != nullptr) {
            cached = reinterpret_cast<FnXInputGetStateNav>(fn);
            return cached;
        }
    }
    return nullptr;
}

struct GamepadNavSnapshot {
    bool connected = false;
    WORD buttons = 0;
    short stickX = 0;
    short stickY = 0;
};

GamepadNavSnapshot PollGamepadForNav() {
    GamepadNavSnapshot snap{};
    const FnXInputGetStateNav getState = ResolveXInputGetStateForNav();
    if (getState == nullptr) {
        return snap;
    }
    for (DWORD slot = 0; slot < 4; ++slot) {
        XINPUT_STATE state{};
        if (getState(slot, &state) != ERROR_SUCCESS) {
            continue;
        }
        snap.connected = true;
        snap.buttons = state.Gamepad.wButtons;
        snap.stickX = state.Gamepad.sThumbLX;
        snap.stickY = state.Gamepad.sThumbLY;
        break;
    }
    return snap;
}

bool KeyboardNavHeld(NavAction action) {
    // Sample via the REAL (unhooked) key state so the trainer-menu keyboard
    // isolation never blinds the menu's own navigation.
    switch (action) {
        case NavAction::Up:
            return (InputHook::ReadRealGetAsyncKeyState(VK_UP) & 0x8000) != 0;
        case NavAction::Down:
            return (InputHook::ReadRealGetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
        case NavAction::Left:
            return (InputHook::ReadRealGetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
        case NavAction::Right:
            return (InputHook::ReadRealGetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
        case NavAction::Activate:
            return (InputHook::ReadRealGetAsyncKeyState(VK_RETURN) & 0x8000) != 0 ||
                   (InputHook::ReadRealGetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
        case NavAction::Back:
            return (InputHook::ReadRealGetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        default:
            return false;
    }
}

bool GamepadNavHeld(NavAction action, const GamepadNavSnapshot& snap) {
    if (!snap.connected) {
        return false;
    }
    constexpr short kStickDeadzone = static_cast<short>(32767 / 2);
    switch (action) {
        case NavAction::Up:
            return (snap.buttons & XINPUT_GAMEPAD_DPAD_UP) != 0 ||
                   snap.stickY < -kStickDeadzone;
        case NavAction::Down:
            return (snap.buttons & XINPUT_GAMEPAD_DPAD_DOWN) != 0 ||
                   snap.stickY > kStickDeadzone;
        case NavAction::Left:
            return (snap.buttons & XINPUT_GAMEPAD_DPAD_LEFT) != 0 ||
                   snap.stickX < -kStickDeadzone ||
                   (snap.buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
        case NavAction::Right:
            return (snap.buttons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0 ||
                   snap.stickX > kStickDeadzone ||
                   (snap.buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
        case NavAction::Activate:
            return (snap.buttons & XINPUT_GAMEPAD_A) != 0;
        case NavAction::Back:
            return (snap.buttons & XINPUT_GAMEPAD_B) != 0;
        default:
            return false;
    }
}

// Samples keyboard + gamepad into one debounced NavFrame. A fresh press fires
// `pressed`; a held input fires `repeat` after the initial delay and then every
// repeat interval (rate-limited, not per-frame).
NavFrame SampleNavInput(int initialDelayMs, int repeatRateMs) {
    NavFrame frame{};
    const GamepadNavSnapshot pad = PollGamepadForNav();
    const auto now = std::chrono::steady_clock::now();

    for (int i = 0; i < static_cast<int>(NavAction::Count); ++i) {
        const NavAction action = static_cast<NavAction>(i);
        const bool heldNow = KeyboardNavHeld(action) || GamepadNavHeld(action, pad);
        NavActionState& state = g_navStates[i];

        if (heldNow) {
            if (!state.wasHeld) {
                frame.pressed[i] = true;
                state.wasHeld = true;
                state.repeating = false;
                state.lastFire = now;
            } else {
                const long intervalMs = state.repeating ? repeatRateMs : initialDelayMs;
                const long elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - state.lastFire).count();
                if (elapsedMs >= intervalMs) {
                    frame.repeat[i] = true;
                    state.repeating = true;
                    state.lastFire = now;
                }
            }
        } else {
            state.wasHeld = false;
            state.repeating = false;
        }
    }
    return frame;
}

void ResetNavState() {
    for (NavActionState& state : g_navStates) {
        state = NavActionState{};
    }
}

// ---------------------------------------------------------------------------
// Screen / state machine (kept deliberately simple: Main + Edit, no framework)
// ---------------------------------------------------------------------------

enum class MenuScreen : int {
    Main = 0,
    Edit = 1
};

enum class MainItem : int {
    OperationMode = 0,
    InterceptControl = 1,
    InputSource = 2,
    KeyBindings = 3,
    ThrottleResponse = 4,
    TapGestures = 5,
    CruisePresets = 6,
    Overlay = 7,
    Hotkeys = 8,
    AdvancedLimits = 9,
    System = 10,
    Count = 11
};

constexpr const char* kMainItemLabels[static_cast<int>(MainItem::Count)] = {
    "Operation Mode",
    "Intercept Control (Hidden Mode)",
    "Input Source",
    "Key Bindings",
    "Throttle Response",
    "Tap Gestures",
    "Cruise Presets",
    "Overlay",
    "Hotkeys",
    "Advanced Limits",
    "System Actions"
};

// Hint line shown for the selected main-screen item (description per selection).
constexpr const char* kMainItemDescriptions[static_cast<int>(MainItem::Count)] = {
    "How throttle ramps up while held and falls back after release.",
    "Off hides the script: raw input passthrough, no HUD. The toggle key still opens this menu.",
    "Choose which devices drive throttle: gamepad trigger, keyboard, or both.",
    "Rebind accelerate / brake keys. Activate starts capture; Esc cancels it.",
    "Set acceleration and release times in seconds (readable across a room).",
    "Enable double/triple-tap cruise gestures and their timing windows.",
    "Edit cruise preset throttle levels (1-255) used by triple-tap upgrades.",
    "HUD overlay visibility, skin, position, scale, alpha, and units.",
    "Menu toggle key (F1-F12) and the emergency disengage kill-switch key.",
    "Controller trigger deadzone and the maximum throttle clamp.",
    "Reset throttle, restore defaults, emergency disengage, save config."
};

MenuScreen g_screen = MenuScreen::Main;
int g_mainSelection = 0;
int g_editSelection = 0;

void OpenEditScreen(int selection) {
    g_screen = MenuScreen::Edit;
    g_editSelection = selection;
}

bool NavVerticalMoved(const NavFrame& frame) {
    return frame.pressed[static_cast<int>(NavAction::Up)] ||
           frame.repeat[static_cast<int>(NavAction::Up)] ||
           frame.pressed[static_cast<int>(NavAction::Down)] ||
           frame.repeat[static_cast<int>(NavAction::Down)];
}

void MoveSelection(int& selection, int itemCount, const NavFrame& frame) {
    if (itemCount <= 0) {
        return;
    }
    if (frame.pressed[static_cast<int>(NavAction::Up)] ||
        frame.repeat[static_cast<int>(NavAction::Up)]) {
        selection = (selection - 1 + itemCount) % itemCount;
    } else if (frame.pressed[static_cast<int>(NavAction::Down)] ||
               frame.repeat[static_cast<int>(NavAction::Down)]) {
        selection = (selection + 1) % itemCount;
    }
}

bool NavActivatePressed(const NavFrame& frame) {
    return frame.pressed[static_cast<int>(NavAction::Activate)];
}

bool NavBackPressed(const NavFrame& frame) {
    return frame.pressed[static_cast<int>(NavAction::Back)];
}

// Row widgets shared by every edit screen. Each returns true when the value
// changed (mouse click and keyboard/gamepad activation share one code path).

bool RenderToggleRow(const char* label, bool* value, bool focused, const NavFrame& frame) {
    const NavRowHighlight highlight(focused);
    const bool mouseChanged = ImGui::Checkbox(label, value);
    if (focused && NavActivatePressed(frame)) {
        *value = !*value;
        return true;
    }
    return mouseChanged;
}

bool RenderCycleRow(
    const char* label,
    int* value,
    const char* const* items,
    int itemCount,
    bool focused,
    const NavFrame& frame
) {
    char rowLabel[160] = {};
    std::snprintf(
        rowLabel,
        sizeof(rowLabel),
        "%s: %s",
        label,
        (*value >= 0 && *value < itemCount) ? items[*value] : items[0]
    );

    const NavRowHighlight highlight(focused);
    const float rowHeight = focused ? kRowHeightFocused : kRowHeightNormal;
    const bool clicked = ImGui::Button(rowLabel, ImVec2(-1.0f, rowHeight));

    if (focused && (clicked || NavActivatePressed(frame) ||
                    frame.pressed[static_cast<int>(NavAction::Right)] ||
                    frame.repeat[static_cast<int>(NavAction::Right)])) {
        *value = (*value + 1) % itemCount;
        return true;
    }
    if (focused && (frame.pressed[static_cast<int>(NavAction::Left)] ||
                    frame.repeat[static_cast<int>(NavAction::Left)])) {
        *value = (*value - 1 + itemCount) % itemCount;
        return true;
    }
    return false;
}

bool RenderSliderRow(
    const char* label,
    float* value,
    float minValue,
    float maxValue,
    const char* format,
    float step,
    bool focused,
    const NavFrame& frame
) {
    const NavRowHighlight highlight(focused);
    const bool widgetChanged = ImGui::SliderFloat(label, value, minValue, maxValue, format);

    bool navChanged = false;
    if (focused) {
        if (frame.pressed[static_cast<int>(NavAction::Left)] ||
            frame.repeat[static_cast<int>(NavAction::Left)]) {
            *value = std::clamp(*value - step, minValue, maxValue);
            navChanged = true;
        }
        if (frame.pressed[static_cast<int>(NavAction::Right)] ||
            frame.repeat[static_cast<int>(NavAction::Right)]) {
            *value = std::clamp(*value + step, minValue, maxValue);
            navChanged = true;
        }
    }
    return widgetChanged || navChanged;
}

bool RenderIntSliderRow(
    const char* label,
    int* value,
    int minValue,
    int maxValue,
    const char* format,
    int step,
    bool focused,
    const NavFrame& frame
) {
    const NavRowHighlight highlight(focused);
    const bool widgetChanged = ImGui::SliderInt(label, value, minValue, maxValue, format);

    bool navChanged = false;
    if (focused) {
        if (frame.pressed[static_cast<int>(NavAction::Left)] ||
            frame.repeat[static_cast<int>(NavAction::Left)]) {
            *value = std::clamp(*value - step, minValue, maxValue);
            navChanged = true;
        }
        if (frame.pressed[static_cast<int>(NavAction::Right)] ||
            frame.repeat[static_cast<int>(NavAction::Right)]) {
            *value = std::clamp(*value + step, minValue, maxValue);
            navChanged = true;
        }
    }
    return widgetChanged || navChanged;
}

bool RenderActionRow(const char* label, bool focused, const NavFrame& frame) {
    const NavRowHighlight highlight(focused);
    const float rowHeight = focused ? kRowHeightFocused : kRowHeightNormal;
    return ImGui::Button(label, ImVec2(-1.0f, rowHeight)) ||
           (focused && NavActivatePressed(frame));
}

void RenderKeyPickerRow(
    const char* label,
    KeyBindTarget target,
    uint32_t currentVk,
    bool allowClear,
    const char* tooltip,
    bool focused,
    const NavFrame& frame
) {
    const bool isWaiting =
        (g_activeKeyBind.load(std::memory_order_acquire) == static_cast<int>(target));

    const NavRowHighlight highlight(focused);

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
    const bool bindClicked = ImGui::Button(btnText.c_str(), ImVec2(210.0f, 0.0f));
    if (isWaiting) {
        ImGui::PopStyleColor();
    }

    if (bindClicked) {
        if (isWaiting) {
            g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
        } else {
            g_activeKeyBind.store(static_cast<int>(target), std::memory_order_release);
        }
    }
    // Keyboard/gamepad activation shares the same capture code path as the click.
    if (focused && NavActivatePressed(frame) && !isWaiting) {
        g_activeKeyBind.store(static_cast<int>(target), std::memory_order_release);
        SetStatusMessage("Press any key to bind (Esc cancels).");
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
                // ImGui's Win32 backend samples real key state for modifier
                // workarounds; mark this thread trusted so keyboard isolation
                // never blinds the menu's own input handling.
                InputHook::TrustedKeyStateScope trustedKeyState;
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
        //    While the menu is open, Esc belongs to menu navigation (back/close);
        //    the kill-switch hotkey still applies when the menu is closed and via
        //    the menu's Emergency Disengage action row.
        if (cfg.emergencyDisengageKey != 0 && vk == cfg.emergencyDisengageKey) {
            const bool menuOpen = g_menuOpen.load(std::memory_order_acquire);
            if (!menuOpen || vk != VK_ESCAPE) {
                InputHook::EmergencyReset();
                LogMsg("INFO", "Emergency disengage triggered via hotkey.");
                SetStatusMessage("Emergency disengage triggered.");
                if (menuOpen) {
                    return TRUE;
                }
                // When menu is closed, allow the key (e.g. ESC) to continue to the game.
            }
        }
    }

    // Input isolation when the trainer menu is open.
    if (g_menuOpen.load(std::memory_order_acquire)) {
        if (ImGui::GetCurrentContext() != nullptr) {
            // ImGui's Win32 backend samples real key state for modifier
            // workarounds; mark this thread trusted so keyboard isolation
            // never blinds the menu's own input handling.
            InputHook::TrustedKeyStateScope trustedKeyState;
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
    g_screen = MenuScreen::Main;
    g_mainSelection = 0;
    g_editSelection = 0;
    ResetNavState();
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
    const bool wasOpen = g_menuOpen.load(std::memory_order_acquire);
    g_menuOpen.store(open, std::memory_order_release);
    InputHook::SetMenuOpen(open);
    if (!open) {
        g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
    }
    if (open && !wasOpen) {
        // Fresh navigation state on every open: Main screen, zeroed selections,
        // and cleared held-key/held-button debounce state.
        g_screen = MenuScreen::Main;
        g_mainSelection = 0;
        g_editSelection = 0;
        ResetNavState();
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

// ---------------------------------------------------------------------------
// Main screen: large right-side list of top-level items with a description
// hint line for the current selection (kept as a hint line, not a popup).
// ---------------------------------------------------------------------------

void RenderMainScreen(const NavFrame& frame) {
    constexpr int itemCount = static_cast<int>(MainItem::Count);

    if (NavVerticalMoved(frame)) {
        MoveSelection(g_mainSelection, itemCount, frame);
    }

    ImGui::Spacing();
    for (int i = 0; i < itemCount; ++i) {
        const bool focused = (i == g_mainSelection);
        const NavRowHighlight highlight(focused);
        const float rowHeight = focused ? kRowHeightFocused : kRowHeightNormal;
        if (ImGui::Button(kMainItemLabels[i], ImVec2(-1.0f, rowHeight))) {
            OpenEditScreen(i);
        }
    }

    if (NavActivatePressed(frame)) {
        OpenEditScreen(g_mainSelection);
    }

    ImGui::Spacing();
    ImGui::Separator();
    // Description hint for the currently selected item.
    ImGui::TextWrapped("%s", kMainItemDescriptions[g_mainSelection]);
    ImGui::Spacing();
    ImGui::TextColored(
        kColorIdle,
        "Arrows / D-pad: move  -  Enter or A: open  -  Esc or B: close menu"
    );
}

// ---------------------------------------------------------------------------
// Edit screens: one bigger panel per main item. Rows are navigated with
// Up/Down, values adjust with Left/Right, and Enter/A activates the row.
// Mouse clicks share the same code path as keyboard/gamepad activation.
// ---------------------------------------------------------------------------

void RenderEditScreenHeader(const char* title) {
    ImGui::Spacing();
    ImGui::TextColored(kColorLock, "%s", title);
    ImGui::TextColored(
        kColorIdle,
        "Up/Down: row  -  Left/Right: adjust  -  Enter/A: activate  -  Esc/B: back"
    );
    ImGui::Separator();
    ImGui::Spacing();
}

void RenderOperationModeEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::OperationMode)]);
    const char* modeItems[] = {
        "Smooth throttle + gradual coast",
        "Smooth throttle + gradual release",
        "Direct throttle (no smoothing)"
    };
    int modeIdx = static_cast<int>(cfg.mode);
    if (RenderCycleRow("Mode", &modeIdx, modeItems, IM_ARRAYSIZE(modeItems), true, frame)) {
        cfg.mode = static_cast<OperationMode>(modeIdx);
        changed = true;
    }
}

void RenderInterceptControlEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::InterceptControl)]);
    if (RenderToggleRow("Intercept Control (hidden mode)", &cfg.interceptControl, true, frame)) {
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
}

void RenderInputSourceEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::InputSource)]);
    const char* sourceItems[] = {
        "Gamepad RT Only",
        "Keyboard Only",
        "Hybrid (Both)"
    };
    int sourceIdx = static_cast<int>(cfg.inputSource);
    if (RenderCycleRow("Input Source", &sourceIdx, sourceItems, IM_ARRAYSIZE(sourceItems), true, frame)) {
        cfg.inputSource = static_cast<InputSource>(sourceIdx);
        changed = true;
    }
}

void RenderKeyBindingsEdit(const ConfigData& cfg, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::KeyBindings)]);

    constexpr int rowCount = 3;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    RenderKeyPickerRow(
        "Primary Throttle Key",
        KeyBindTarget::PrimaryGas,
        cfg.gasKeyVirtualCode,
        false,
        "Primary keyboard accelerate key (default: W).",
        g_editSelection == 0,
        frame
    );
    RenderKeyPickerRow(
        "Secondary Throttle Key",
        KeyBindTarget::SecondaryGas,
        cfg.secondaryGasKeyVirtualCode,
        true,
        "Optional secondary keyboard accelerate key (default: Up Arrow).",
        g_editSelection == 1,
        frame
    );
    RenderKeyPickerRow(
        "Brake / Cancel Key",
        KeyBindTarget::Brake,
        cfg.brakeKeyVirtualCode,
        false,
        "Cancels active cruise control and zeroes throttle unconditionally (default: S).",
        g_editSelection == 2,
        frame
    );
}

void RenderThrottleResponseEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::ThrottleResponse)]);

    constexpr int rowCount = 2;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    float accelerationTime = std::clamp(
        TimeForFullScale(cfg.rampUpSpeed),
        kAccelerationTimeMinSeconds,
        kAccelerationTimeMaxSeconds);
    if (RenderSliderRow(
            "Acceleration time (0-100%)",
            &accelerationTime,
            kAccelerationTimeMinSeconds,
            kAccelerationTimeMaxSeconds,
            "%.1f s",
            0.1f,
            g_editSelection == 0,
            frame)) {
        cfg.rampUpSpeed = SpeedForFullScale(accelerationTime);
        changed = true;
    }

    const bool coastMode = cfg.mode == OperationMode::CoastAndCatchUp;
    const float minReleaseTime = coastMode
        ? kCoastReleaseTimeMinSeconds : kLinearReleaseTimeMinSeconds;
    const float maxReleaseTime = coastMode
        ? kCoastReleaseTimeMaxSeconds : kLinearReleaseTimeMaxSeconds;
    float releaseTime = std::clamp(
        TimeForFullScale(coastMode ? cfg.coastFallSpeed : cfg.releaseDropSpeed),
        minReleaseTime,
        maxReleaseTime);
    if (RenderSliderRow(
            "Release time (100-0%)",
            &releaseTime,
            minReleaseTime,
            maxReleaseTime,
            "%.1f s",
            0.1f,
            g_editSelection == 1,
            frame)) {
        const float releaseSpeed = SpeedForFullScale(releaseTime);
        if (coastMode) {
            cfg.coastFallSpeed = releaseSpeed;
        } else {
            cfg.releaseDropSpeed = releaseSpeed;
        }
        changed = true;
    }
}

void RenderTapGesturesEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::TapGestures)]);

    constexpr int rowCount = 7;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderToggleRow("Enable Double-Tap", &cfg.doubleTapEnabled, g_editSelection == 0, frame)) {
        changed = true;
    }
    if (RenderToggleRow("Enable Triple-Tap", &cfg.tripleTapEnabled, g_editSelection == 1, frame)) {
        changed = true;
    }
    if (RenderIntSliderRow("Double-Tap Window (ms)", &cfg.doubleTapWindowMs,
                           100, 600, "%d ms", 5, g_editSelection == 2, frame)) {
        changed = true;
    }
    if (RenderIntSliderRow("Triple-Tap Window (ms)", &cfg.tripleTapWindowMs,
                           100, 600, "%d ms", 5, g_editSelection == 3, frame)) {
        changed = true;
    }
    if (RenderIntSliderRow("Debounce Confirmation (ms)", &cfg.debounceConfirmationMs,
                           50, 600, "%d ms", 5, g_editSelection == 4, frame)) {
        changed = true;
    }
    if (RenderToggleRow("Cancel on Brake", &cfg.cancelOnBrake, g_editSelection == 5, frame)) {
        changed = true;
    }

    const char* behaviorItems[] = {
        "Cycle Through List",
        "Fixed Slot (Preset 1)"
    };
    int behaviorIdx = static_cast<int>(cfg.tripleTapBehavior);
    if (RenderCycleRow("Triple-Tap Behavior", &behaviorIdx, behaviorItems,
                       IM_ARRAYSIZE(behaviorItems), g_editSelection == 6, frame)) {
        cfg.tripleTapBehavior = static_cast<TripleTapBehavior>(behaviorIdx);
        changed = true;
    }
}

void RenderCruisePresetsEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::CruisePresets)]);

    const std::size_t presetCount = cfg.presetLevels.size();
    int actionRowCount = 1;  // Reset Presets is always present.
    if (presetCount < 8) {
        ++actionRowCount;    // Add Preset
    }
    if (presetCount > 1) {
        ++actionRowCount;    // Remove Last Preset
    }
    const int rowCount = static_cast<int>(presetCount) + actionRowCount;

    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    for (std::size_t i = 0; i < presetCount; ++i) {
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

        ImGui::SetNextItemWidth(300.0f);
        if (RenderIntSliderRow(sliderLabel, &levelVal, 1, 255, "%d", 5,
                               g_editSelection == static_cast<int>(i), frame)) {
            cfg.presetLevels[i] = static_cast<uint8_t>(std::clamp(levelVal, 1, 255));
            changed = true;
            g_presetCsvDirty = true;
        }

        if (presetCount > 1) {
            ImGui::SameLine();
            std::string rmId = "Remove##rm_preset_" + std::to_string(i);
            if (ImGui::Button(rmId.c_str())) {
                cfg.presetLevels.erase(cfg.presetLevels.begin() + i);
                changed = true;
                g_presetCsvDirty = true;
            }
        }
    }

    int nextRow = static_cast<int>(presetCount);
    if (presetCount < 8) {
        if (RenderActionRow("Add Preset", g_editSelection == nextRow, frame)) {
            cfg.presetLevels.push_back(128);
            changed = true;
            g_presetCsvDirty = true;
        }
        ++nextRow;
    }
    if (presetCount > 1) {
        if (RenderActionRow("Remove Last Preset", g_editSelection == nextRow, frame)) {
            cfg.presetLevels.pop_back();
            changed = true;
            g_presetCsvDirty = true;
        }
        ++nextRow;
    }
    if (RenderActionRow("Reset Presets (25/50/75/100%)", g_editSelection == nextRow, frame)) {
        cfg.presetLevels = {64, 128, 192, 255};
        changed = true;
        g_presetCsvDirty = true;
        SetStatusMessage("Presets reset to 64, 128, 192, 255.");
    }

    // Quick CSV editing stays mouse-only (keyboard typing is not part of nav).
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted("Raw CSV (mouse)");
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
}

void RenderOverlayEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::Overlay)]);

    constexpr int rowCount = 7;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderToggleRow("Show Overlay", &cfg.showOverlay, g_editSelection == 0, frame)) {
        changed = true;
    }

    const char* skinItems[] = {
        "Linear Bar",
        "Dial Gauge",
        "Rally Arc",
        "Minimal Badge"
    };
    int skinIdx = static_cast<int>(cfg.skin);
    if (RenderCycleRow("Skin", &skinIdx, skinItems, IM_ARRAYSIZE(skinItems),
                       g_editSelection == 1, frame)) {
        cfg.skin = static_cast<OverlaySkin>(skinIdx);
        changed = true;
    }

    float positionX = cfg.positionX;
    if (RenderSliderRow("Position X", &positionX, 0.0f, 7680.0f, "%.1f", 10.0f,
                        g_editSelection == 2, frame)) {
        cfg.positionX = positionX;
        changed = true;
    }
    float positionY = cfg.positionY;
    if (RenderSliderRow("Position Y", &positionY, 0.0f, 7680.0f, "%.1f", 10.0f,
                        g_editSelection == 3, frame)) {
        cfg.positionY = positionY;
        changed = true;
    }

    if (RenderSliderRow("Scale", &cfg.scale, 0.5f, 2.0f, "%.2fx", 0.05f,
                        g_editSelection == 4, frame)) {
        changed = true;
    }
    if (RenderSliderRow("Alpha", &cfg.alpha, 0.1f, 1.0f, "%.2f", 0.05f,
                        g_editSelection == 5, frame)) {
        changed = true;
    }

    const char* unitItems[] = {
        "0-255 (RAW)",
        "0-100%"
    };
    int unitsIdx = static_cast<int>(cfg.units);
    if (RenderCycleRow("Units", &unitsIdx, unitItems, IM_ARRAYSIZE(unitItems),
                       g_editSelection == 6, frame)) {
        cfg.units = static_cast<OverlayUnits>(unitsIdx);
        changed = true;
    }
}

void RenderHotkeysEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::Hotkeys)]);

    constexpr int rowCount = 2;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    int toggleIdx = 7;  // Default F8
    for (int i = 0; i < 12; ++i) {
        if (cfg.toggleMenuKey == kFunctionKeyCodes[i]) {
            toggleIdx = i;
            break;
        }
    }
    if (RenderCycleRow("Toggle Menu Key", &toggleIdx, kFunctionKeyLabels, 12,
                       g_editSelection == 0, frame)) {
        cfg.toggleMenuKey = kFunctionKeyCodes[toggleIdx];
        changed = true;
        SetStatusMessage("Menu toggle key set to " + FormatVirtualKeyName(cfg.toggleMenuKey));
    }

    RenderKeyPickerRow(
        "Kill-Switch Hotkey",
        KeyBindTarget::EmergencyDisengage,
        cfg.emergencyDisengageKey,
        true,
        "Emergency disengage hotkey to immediately cancel cruise and zero throttle.",
        g_editSelection == 1,
        frame
    );
}

void RenderAdvancedLimitsEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::AdvancedLimits)]);

    constexpr int rowCount = 2;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderIntSliderRow("Controller trigger threshold", &cfg.triggerThreshold,
                           0, 254, "%d", 5, g_editSelection == 0, frame)) {
        changed = true;
    }

    int throttleLimitPercent = std::clamp(
        static_cast<int>(std::lround(
            static_cast<float>(cfg.maxGas) * 100.0f / kGasOutputRange)),
        1,
        100);
    if (RenderIntSliderRow("Maximum throttle", &throttleLimitPercent, 1, 100, "%d%%", 1,
                           g_editSelection == 1, frame)) {
        cfg.maxGas = std::max(
            1,
            static_cast<int>(std::lround(
                static_cast<float>(throttleLimitPercent) *
                kGasOutputRange / 100.0f)));
        changed = true;
    }
}

void RenderSystemEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    (void)cfg;
    (void)changed;
    RenderEditScreenHeader(kMainItemLabels[static_cast<int>(MainItem::System)]);

    constexpr int rowCount = 4;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderActionRow("Reset Throttle to 0", g_editSelection == 0, frame)) {
        InputHook::EmergencyReset();
        SetStatusMessage("Throttle register reset to 0.");
        LogMsg("INFO", "Throttle register manually reset to 0.");
    }
    if (RenderActionRow("Restore Defaults", g_editSelection == 1, frame)) {
        ConfigManager::Instance().RestoreDefaults();
        g_presetCsvDirty = true;
        SetStatusMessage("Defaults restored (not yet saved to disk).");
        LogMsg("INFO", "Configuration restored to default values.");
    }

    ImGui::PushStyleColor(ImGuiCol_Button, kColorDanger);
    if (RenderActionRow("Emergency Disengage", g_editSelection == 2, frame)) {
        InputHook::EmergencyReset();
        SetStatusMessage("Emergency disengage executed.");
        LogMsg("INFO", "Emergency disengage button pressed.");
    }
    ImGui::PopStyleColor();

    if (RenderActionRow("Save Config (SmoothGas.ini)", g_editSelection == 3, frame)) {
        if (ConfigManager::Instance().SaveConfig()) {
            SetStatusMessage("Saved configuration to SmoothGas.ini.");
            LogMsg("INFO", "Configuration saved to SmoothGas.ini.");
        } else {
            const std::string err = ConfigManager::Instance().GetLastError();
            SetStatusMessage("Save failed: " + err);
            LogMsg("ERROR", "Failed to save SmoothGas.ini: " + err);
        }
    }
}

void RenderEditScreen(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    switch (static_cast<MainItem>(std::clamp(
        g_mainSelection, 0, static_cast<int>(MainItem::Count) - 1))) {
        case MainItem::OperationMode:
            RenderOperationModeEdit(cfg, changed, frame);
            break;
        case MainItem::InterceptControl:
            RenderInterceptControlEdit(cfg, changed, frame);
            break;
        case MainItem::InputSource:
            RenderInputSourceEdit(cfg, changed, frame);
            break;
        case MainItem::KeyBindings:
            RenderKeyBindingsEdit(cfg, frame);
            break;
        case MainItem::ThrottleResponse:
            RenderThrottleResponseEdit(cfg, changed, frame);
            break;
        case MainItem::TapGestures:
            RenderTapGesturesEdit(cfg, changed, frame);
            break;
        case MainItem::CruisePresets:
            RenderCruisePresetsEdit(cfg, changed, frame);
            break;
        case MainItem::Overlay:
            RenderOverlayEdit(cfg, changed, frame);
            break;
        case MainItem::Hotkeys:
            RenderHotkeysEdit(cfg, changed, frame);
            break;
        case MainItem::AdvancedLimits:
            RenderAdvancedLimitsEdit(cfg, changed, frame);
            break;
        case MainItem::System:
            RenderSystemEdit(cfg, changed, frame);
            break;
        default:
            break;
    }
}

void Render() {
    ImGuiIO& io = ImGui::GetIO();
    const bool open = g_menuOpen.load(std::memory_order_acquire);
    io.MouseDrawCursor = open;

    ConfigData cfg = ConfigManager::Instance().GetSnapshot();

    if (!open) {
        io.FontGlobalScale = 1.0f;
        return;
    }

    // TV/couch friendliness: scale all menu fonts through the global font
    // scale (no font rebuild needed). Overlay text drawn later in the same
    // frame scales too while the menu is open; it resets to 1.0 when closed.
    io.FontGlobalScale = cfg.menuFontScale;

    if (g_presetCsvDirty) {
        SyncCsvBuffer(cfg.presetLevels);
    }

    // Keyboard/gamepad navigation. While a key binding is being captured, the
    // WndProc owns the next key press, so navigation is ignored and the
    // debounce state is cleared to avoid stale edges after capture ends.
    NavFrame frame{};
    if (g_activeKeyBind.load(std::memory_order_acquire) !=
        static_cast<int>(KeyBindTarget::None)) {
        ResetNavState();
    } else {
        frame = SampleNavInput(cfg.navInitialDelayMs, cfg.navRepeatRateMs);
    }

    if (NavBackPressed(frame)) {
        if (g_screen == MenuScreen::Edit) {
            g_screen = MenuScreen::Main;
            g_editSelection = 0;
        } else {
            SetMenuOpen(false);
        }
    }

    // Right-side placement so the menu reads comfortably from a couch / TV.
    const float windowWidth = 560.0f;
    ImGui::SetNextWindowPos(
        ImVec2(io.DisplaySize.x - windowWidth - 24.0f, 24.0f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(windowWidth, 640.0f), ImGuiCond_FirstUseEver);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 10.0f));

    bool windowOpen = open;
    if (!ImGui::Begin("SmoothGas - Throttle Controller", &windowOpen, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        ImGui::PopStyleVar(2);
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

    bool changed = false;
    if (g_screen == MenuScreen::Edit) {
        RenderEditScreen(cfg, changed, frame);
    } else {
        RenderMainScreen(frame);
    }

    if (changed) {
        ConfigManager::Instance().Update([&](ConfigData& target) {
            target = cfg;
        });
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace SmoothGas::TrainerMenu
