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
#include "i18n.h"
#include "imgui.h"
#include "input_hook.h"
#include "menu_help_panel.h"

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
    SetStatusMessage(std::string(I18n::T(I18n::TextId::StatusKeyBound)) + ": " + keyLabel);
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

struct GamepadNavSnapshot {
    bool connected = false;
    WORD buttons = 0;
    short stickX = 0;
    short stickY = 0;
};

// Polls the REAL (unhooked) XInput state via InputHook so gamepad isolation
// while the menu is open never blinds the menu's own navigation. Polling is
// only done while the menu is open, and gas logic is inert then, so menu
// navigation input can never leak into the game.
GamepadNavSnapshot PollGamepadForNav() {
    GamepadNavSnapshot snap{};
    for (DWORD slot = 0; slot < 4; ++slot) {
        XINPUT_STATE state{};
        if (InputHook::ReadRealXInputGetState(slot, &state) != ERROR_SUCCESS) {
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
    Language = 10,
    System = 11,
    Count = 12
};

// Localized label and description TextIds per main-screen item (order matches
// the MainItem enum). Actual strings come from the I18n tables.
constexpr I18n::TextId kMainItemTextIds[static_cast<int>(MainItem::Count)] = {
    I18n::TextId::MainOperationMode,
    I18n::TextId::MainInterceptControl,
    I18n::TextId::MainInputSource,
    I18n::TextId::MainKeyBindings,
    I18n::TextId::MainThrottleResponse,
    I18n::TextId::MainTapGestures,
    I18n::TextId::MainCruisePresets,
    I18n::TextId::MainOverlay,
    I18n::TextId::MainHotkeys,
    I18n::TextId::MainAdvancedLimits,
    I18n::TextId::MainLanguage,
    I18n::TextId::MainSystem
};

// Hint line shown for the selected main-screen item (description per selection).
constexpr I18n::TextId kMainItemDescriptionIds[static_cast<int>(MainItem::Count)] = {
    I18n::TextId::DescOperationMode,
    I18n::TextId::DescInterceptControl,
    I18n::TextId::DescInputSource,
    I18n::TextId::DescKeyBindings,
    I18n::TextId::DescThrottleResponse,
    I18n::TextId::DescTapGestures,
    I18n::TextId::DescCruisePresets,
    I18n::TextId::DescOverlay,
    I18n::TextId::DescHotkeys,
    I18n::TextId::DescAdvancedLimits,
    I18n::TextId::DescLanguage,
    I18n::TextId::DescSystem
};

// Deep help-panel description per main-screen item (order matches MainItem
// and the label/description arrays above). Shown in the side help panel.
constexpr I18n::TextId kMainHelpIds[static_cast<int>(MainItem::Count)] = {
    I18n::TextId::HelpMainOperationMode,
    I18n::TextId::HelpMainInterceptControl,
    I18n::TextId::HelpMainInputSource,
    I18n::TextId::HelpMainKeyBindings,
    I18n::TextId::HelpMainThrottleResponse,
    I18n::TextId::HelpMainTapGestures,
    I18n::TextId::HelpMainCruisePresets,
    I18n::TextId::HelpMainOverlay,
    I18n::TextId::HelpMainHotkeys,
    I18n::TextId::HelpMainAdvancedLimits,
    I18n::TextId::HelpMainLanguage,
    I18n::TextId::HelpMainSystem
};

// Per-value effect texts for cycle rows, parallel to each row's item list.
constexpr I18n::TextId kModeValueEffectIds[3] = {
    I18n::TextId::HelpValueModeSmoothCoast,
    I18n::TextId::HelpValueModeSmoothRelease,
    I18n::TextId::HelpValueModeDirect
};
constexpr I18n::TextId kSourceValueEffectIds[3] = {
    I18n::TextId::HelpValueSourceGamepadOnly,
    I18n::TextId::HelpValueSourceKeyboardOnly,
    I18n::TextId::HelpValueSourceHybrid
};
constexpr I18n::TextId kBehaviorValueEffectIds[2] = {
    I18n::TextId::HelpValueBehaviorCycleList,
    I18n::TextId::HelpValueBehaviorFixedSlot
};
constexpr I18n::TextId kSkinValueEffectIds[4] = {
    I18n::TextId::HelpValueSkinLinearBar,
    I18n::TextId::HelpValueSkinDialGauge,
    I18n::TextId::HelpValueSkinRallyArc,
    I18n::TextId::HelpValueSkinMinimalBadge
};
constexpr I18n::TextId kUnitsValueEffectIds[2] = {
    I18n::TextId::HelpValueUnitsRaw,
    I18n::TextId::HelpValueUnitsPercent
};
constexpr I18n::TextId kLanguageValueEffectIds[2] = {
    I18n::TextId::HelpValueLanguageEnglish,
    I18n::TextId::HelpValueLanguageRussian
};
// Every menu-key choice shares the same effect text (count 1 -> clamped index 0).
constexpr I18n::TextId kMenuKeyValueEffectIds[1] = {
    I18n::TextId::HelpValueMenuKeyNow
};

// ---------------------------------------------------------------------------
// Help-panel description selection.
//
// Rows register themselves while they render. Resolution order: the hovered
// row (IsItemHovered) beats the keyboard-focused row, which beats the
// section's general description. Cycle rows additionally carry the effect
// text of the currently selected value. The panel consumes the winner at the
// end of the frame (HelpPanel::SetContent / Render).
// ---------------------------------------------------------------------------

struct RowHelp {
    I18n::TextId rowId = I18n::TextId::Count;      // parameter description
    const I18n::TextId* valueEffectIds = nullptr;  // per-value effects (cycles)
    int valueEffectCount = 0;
};

struct HelpCandidate {
    std::string title;
    I18n::TextId rowId = I18n::TextId::Count;
    I18n::TextId valueId = I18n::TextId::Count;
};

bool g_helpHoverValid = false;
bool g_helpFocusValid = false;
HelpCandidate g_helpHover;
HelpCandidate g_helpFocus;

// ImGui id suffixes ("##...") are stripped so panel titles stay clean.
std::string HelpTitleFromLabel(const char* label) {
    std::string_view view(label);
    const std::size_t suffix = view.find("##");
    if (suffix != std::string_view::npos) {
        view.remove_suffix(view.size() - suffix);
    }
    return std::string(view);
}

void RegisterRowHelp(const char* label, const RowHelp& help, bool focused, bool hovered,
                     I18n::TextId valueId = I18n::TextId::Count) {
    if (focused) {
        g_helpFocus = HelpCandidate{HelpTitleFromLabel(label), help.rowId, valueId};
        g_helpFocusValid = true;
    }
    if (hovered) {
        g_helpHover = HelpCandidate{HelpTitleFromLabel(label), help.rowId, valueId};
        g_helpHoverValid = true;
    }
}

// Fills a const char* array with the localized strings for a list of TextIds
// (used for cycle-row item lists).
void BuildLocalizedItems(const I18n::TextId* ids, int count, const char** out) {
    for (int i = 0; i < count; ++i) {
        out[i] = I18n::T(ids[i]);
    }
}

MenuScreen g_screen = MenuScreen::Main;
int g_mainSelection = 0;
int g_editSelection = 0;

void OpenEditScreen(int selection) {
    g_screen = MenuScreen::Edit;
    g_editSelection = selection;
    // Screen change: the help panel starts fresh (scroll back at the top).
    HelpPanel::Reset();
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

bool RenderToggleRow(const char* label, bool* value, bool focused, const RowHelp& help,
                     const NavFrame& frame) {
    const NavRowHighlight highlight(focused);
    const bool mouseChanged = ImGui::Checkbox(label, value);
    RegisterRowHelp(label, help, focused, ImGui::IsItemHovered());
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
    const RowHelp& help,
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

    // Effect text of the currently selected value (clamped into range).
    I18n::TextId valueId = I18n::TextId::Count;
    if (help.valueEffectIds != nullptr && help.valueEffectCount > 0) {
        valueId = help.valueEffectIds[std::clamp(*value, 0, help.valueEffectCount - 1)];
    }
    RegisterRowHelp(label, help, focused, ImGui::IsItemHovered(), valueId);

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
    const RowHelp& help,
    const NavFrame& frame
) {
    const NavRowHighlight highlight(focused);
    const bool widgetChanged = ImGui::SliderFloat(label, value, minValue, maxValue, format);
    RegisterRowHelp(label, help, focused, ImGui::IsItemHovered());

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
    const RowHelp& help,
    const NavFrame& frame
) {
    const NavRowHighlight highlight(focused);
    const bool widgetChanged = ImGui::SliderInt(label, value, minValue, maxValue, format);
    RegisterRowHelp(label, help, focused, ImGui::IsItemHovered());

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

bool RenderActionRow(const char* label, bool focused, const RowHelp& help,
                     const NavFrame& frame) {
    const NavRowHighlight highlight(focused);
    const float rowHeight = focused ? kRowHeightFocused : kRowHeightNormal;
    const bool clicked = ImGui::Button(label, ImVec2(-1.0f, rowHeight));
    RegisterRowHelp(label, help, focused, ImGui::IsItemHovered());
    return clicked || (focused && NavActivatePressed(frame));
}

void RenderKeyPickerRow(
    const char* label,
    KeyBindTarget target,
    uint32_t currentVk,
    bool allowClear,
    const char* tooltip,
    bool focused,
    const RowHelp& help,
    const NavFrame& frame
) {
    const bool isWaiting =
        (g_activeKeyBind.load(std::memory_order_acquire) == static_cast<int>(target));

    const NavRowHighlight highlight(focused);

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    const bool labelHovered = ImGui::IsItemHovered();
    if (tooltip != nullptr && labelHovered) {
        ImGui::SetTooltip("%s", tooltip);
    }

    ImGui::SameLine(200.0f);

    std::string btnText;
    if (isWaiting) {
        btnText = I18n::T(I18n::TextId::KeyPickerWaiting);
    } else {
        btnText = FormatVirtualKeyName(currentVk);
    }
    btnText += "##bind_";
    btnText += std::to_string(static_cast<int>(target));

    if (isWaiting) {
        ImGui::PushStyleColor(ImGuiCol_Button, kColorLock);
    }
    const bool bindClicked = ImGui::Button(btnText.c_str(), ImVec2(210.0f, 0.0f));
    const bool bindHovered = ImGui::IsItemHovered();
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
        SetStatusMessage(I18n::T(I18n::TextId::StatusPressKeyToBind));
    }

    bool clearHovered = false;
    if (allowClear) {
        ImGui::SameLine();
        std::string clearId = std::string(I18n::T(I18n::TextId::ButtonClear)) +
                              "##clr_" + std::to_string(static_cast<int>(target));
        if (ImGui::Button(clearId.c_str())) {
            g_activeKeyBind.store(static_cast<int>(KeyBindTarget::None), std::memory_order_release);
            ApplyCapturedKey(target, 0x00);
        }
        clearHovered = ImGui::IsItemHovered();
    }

    // The row spans label text + bind button (+ optional clear button); any
    // of them hovering counts as the row being hovered.
    RegisterRowHelp(label, help, focused, labelHovered || bindHovered || clearHovered);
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
                SetStatusMessage(I18n::T(I18n::TextId::StatusKeyBindingCancelled));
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
                SetStatusMessage(I18n::T(I18n::TextId::StatusEmergencyHotkey));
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
        // Menu closed: clear the help panel content and its scroll state.
        HelpPanel::Reset();
    }
    if (open && !wasOpen) {
        // Fresh navigation state on every open: Main screen, zeroed selections,
        // and cleared held-key/held-button debounce state.
        g_screen = MenuScreen::Main;
        g_mainSelection = 0;
        g_editSelection = 0;
        ResetNavState();
        // Fresh help panel on every open.
        HelpPanel::Reset();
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
        if (ImGui::Button(I18n::T(kMainItemTextIds[i]), ImVec2(-1.0f, rowHeight))) {
            OpenEditScreen(i);
        }
        RegisterRowHelp(I18n::T(kMainItemTextIds[i]),
                        RowHelp{kMainHelpIds[i]}, focused, ImGui::IsItemHovered());
    }

    if (NavActivatePressed(frame)) {
        OpenEditScreen(g_mainSelection);
    }

    ImGui::Spacing();
    ImGui::Separator();
    // Description hint for the currently selected item.
    ImGui::TextWrapped("%s", I18n::T(kMainItemDescriptionIds[g_mainSelection]));
    ImGui::Spacing();
    ImGui::TextColored(
        kColorIdle,
        "%s",
        I18n::T(I18n::TextId::NavMainHint)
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
        "%s",
        I18n::T(I18n::TextId::NavEditHint)
    );
    ImGui::Separator();
    ImGui::Spacing();
}

void RenderOperationModeEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::OperationMode)]));
    constexpr I18n::TextId kModeIds[3] = {
        I18n::TextId::ModeSmoothCoast,
        I18n::TextId::ModeSmoothRelease,
        I18n::TextId::ModeDirect
    };
    const char* modeItems[3] = {};
    BuildLocalizedItems(kModeIds, IM_ARRAYSIZE(kModeIds), modeItems);
    int modeIdx = static_cast<int>(cfg.mode);
    if (RenderCycleRow(I18n::T(I18n::TextId::RowMode), &modeIdx, modeItems, IM_ARRAYSIZE(modeItems), true,
                       RowHelp{I18n::TextId::HelpRowMode, kModeValueEffectIds, 3}, frame)) {
        cfg.mode = static_cast<OperationMode>(modeIdx);
        changed = true;
    }
}

void RenderInterceptControlEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::InterceptControl)]));
    if (RenderToggleRow(I18n::T(I18n::TextId::RowInterceptControl), &cfg.interceptControl, true,
                        RowHelp{I18n::TextId::HelpRowInterceptControl}, frame)) {
        changed = true;
        if (!cfg.interceptControl) {
            InputHook::EmergencyReset();
            SetStatusMessage(I18n::T(I18n::TextId::StatusHiddenMode));
            LogMsg("INFO", "InterceptControl disabled; script hidden, throttle reset to 0.");
        } else {
            SetStatusMessage(I18n::T(I18n::TextId::StatusInterceptEnabled));
            LogMsg("INFO", "InterceptControl re-enabled; throttle processing active.");
        }
    }
}

void RenderInputSourceEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::InputSource)]));
    constexpr I18n::TextId kSourceIds[3] = {
        I18n::TextId::SourceGamepadOnly,
        I18n::TextId::SourceKeyboardOnly,
        I18n::TextId::SourceHybrid
    };
    const char* sourceItems[3] = {};
    BuildLocalizedItems(kSourceIds, IM_ARRAYSIZE(kSourceIds), sourceItems);
    int sourceIdx = static_cast<int>(cfg.inputSource);
    if (RenderCycleRow(I18n::T(I18n::TextId::MainInputSource), &sourceIdx, sourceItems, IM_ARRAYSIZE(sourceItems), true,
                       RowHelp{I18n::TextId::HelpRowInputSource, kSourceValueEffectIds, 3}, frame)) {
        cfg.inputSource = static_cast<InputSource>(sourceIdx);
        changed = true;
    }
}

void RenderKeyBindingsEdit(const ConfigData& cfg, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::KeyBindings)]));

    constexpr int rowCount = 3;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    RenderKeyPickerRow(
        I18n::T(I18n::TextId::RowPrimaryThrottleKey),
        KeyBindTarget::PrimaryGas,
        cfg.gasKeyVirtualCode,
        false,
        I18n::T(I18n::TextId::TipPrimaryThrottleKey),
        g_editSelection == 0,
        RowHelp{I18n::TextId::HelpRowPrimaryThrottleKey},
        frame
    );
    RenderKeyPickerRow(
        I18n::T(I18n::TextId::RowSecondaryThrottleKey),
        KeyBindTarget::SecondaryGas,
        cfg.secondaryGasKeyVirtualCode,
        true,
        I18n::T(I18n::TextId::TipSecondaryThrottleKey),
        g_editSelection == 1,
        RowHelp{I18n::TextId::HelpRowSecondaryThrottleKey},
        frame
    );
    RenderKeyPickerRow(
        I18n::T(I18n::TextId::RowBrakeKey),
        KeyBindTarget::Brake,
        cfg.brakeKeyVirtualCode,
        false,
        I18n::T(I18n::TextId::TipBrakeKey),
        g_editSelection == 2,
        RowHelp{I18n::TextId::HelpRowBrakeKey},
        frame
    );
}

void RenderThrottleResponseEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::ThrottleResponse)]));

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
            I18n::T(I18n::TextId::RowAccelerationTime),
            &accelerationTime,
            kAccelerationTimeMinSeconds,
            kAccelerationTimeMaxSeconds,
            "%.1f s",
            0.1f,
            g_editSelection == 0,
            RowHelp{I18n::TextId::HelpRowAccelerationTime},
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
            I18n::T(I18n::TextId::RowReleaseTime),
            &releaseTime,
            minReleaseTime,
            maxReleaseTime,
            "%.1f s",
            0.1f,
            g_editSelection == 1,
            RowHelp{I18n::TextId::HelpRowReleaseTime},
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
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::TapGestures)]));

    constexpr int rowCount = 7;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderToggleRow(I18n::T(I18n::TextId::RowEnableDoubleTap), &cfg.doubleTapEnabled, g_editSelection == 0,
                        RowHelp{I18n::TextId::HelpRowEnableDoubleTap}, frame)) {
        changed = true;
    }
    if (RenderToggleRow(I18n::T(I18n::TextId::RowEnableTripleTap), &cfg.tripleTapEnabled, g_editSelection == 1,
                        RowHelp{I18n::TextId::HelpRowEnableTripleTap}, frame)) {
        changed = true;
    }
    if (RenderIntSliderRow(I18n::T(I18n::TextId::RowDoubleTapWindow), &cfg.doubleTapWindowMs,
                           100, 600, "%d ms", 5, g_editSelection == 2,
                           RowHelp{I18n::TextId::HelpRowDoubleTapWindow}, frame)) {
        changed = true;
    }
    if (RenderIntSliderRow(I18n::T(I18n::TextId::RowTripleTapWindow), &cfg.tripleTapWindowMs,
                           100, 600, "%d ms", 5, g_editSelection == 3,
                           RowHelp{I18n::TextId::HelpRowTripleTapWindow}, frame)) {
        changed = true;
    }
    if (RenderIntSliderRow(I18n::T(I18n::TextId::RowDebounceConfirmation), &cfg.debounceConfirmationMs,
                           50, 600, "%d ms", 5, g_editSelection == 4,
                           RowHelp{I18n::TextId::HelpRowDebounceConfirmation}, frame)) {
        changed = true;
    }
    if (RenderToggleRow(I18n::T(I18n::TextId::RowCancelOnBrake), &cfg.cancelOnBrake, g_editSelection == 5,
                        RowHelp{I18n::TextId::HelpRowCancelOnBrake}, frame)) {
        changed = true;
    }

    constexpr I18n::TextId kBehaviorIds[2] = {
        I18n::TextId::BehaviorCycleList,
        I18n::TextId::BehaviorFixedSlot
    };
    const char* behaviorItems[2] = {};
    BuildLocalizedItems(kBehaviorIds, IM_ARRAYSIZE(kBehaviorIds), behaviorItems);
    int behaviorIdx = static_cast<int>(cfg.tripleTapBehavior);
    if (RenderCycleRow(I18n::T(I18n::TextId::RowTripleTapBehavior), &behaviorIdx, behaviorItems,
                       IM_ARRAYSIZE(behaviorItems), g_editSelection == 6,
                       RowHelp{I18n::TextId::HelpRowTripleTapBehavior, kBehaviorValueEffectIds, 2}, frame)) {
        cfg.tripleTapBehavior = static_cast<TripleTapBehavior>(behaviorIdx);
        changed = true;
    }
}

void RenderCruisePresetsEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::CruisePresets)]));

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
            "%s %zu (%.0f%%)##preset_%zu",
            I18n::T(I18n::TextId::PresetWord),
            i + 1,
            static_cast<double>(pct),
            i
        );

        ImGui::SetNextItemWidth(300.0f);
        if (RenderIntSliderRow(sliderLabel, &levelVal, 1, 255, "%d", 5,
                               g_editSelection == static_cast<int>(i),
                               RowHelp{I18n::TextId::HelpRowPreset}, frame)) {
            cfg.presetLevels[i] = static_cast<uint8_t>(std::clamp(levelVal, 1, 255));
            changed = true;
            g_presetCsvDirty = true;
        }

        if (presetCount > 1) {
            ImGui::SameLine();
            std::string rmId = std::string(I18n::T(I18n::TextId::ButtonRemove)) +
                               "##rm_preset_" + std::to_string(i);
            if (ImGui::Button(rmId.c_str())) {
                cfg.presetLevels.erase(cfg.presetLevels.begin() + i);
                changed = true;
                g_presetCsvDirty = true;
            }
            // Hovering the per-preset remove button describes the preset row.
            if (ImGui::IsItemHovered()) {
                RegisterRowHelp(sliderLabel, RowHelp{I18n::TextId::HelpRowPreset},
                                g_editSelection == static_cast<int>(i), true);
            }
        }
    }

    int nextRow = static_cast<int>(presetCount);
    if (presetCount < 8) {
        if (RenderActionRow(I18n::T(I18n::TextId::ActionAddPreset), g_editSelection == nextRow,
                            RowHelp{I18n::TextId::HelpRowAddPreset}, frame)) {
            cfg.presetLevels.push_back(128);
            changed = true;
            g_presetCsvDirty = true;
        }
        ++nextRow;
    }
    if (presetCount > 1) {
        if (RenderActionRow(I18n::T(I18n::TextId::ActionRemoveLastPreset), g_editSelection == nextRow,
                            RowHelp{I18n::TextId::HelpRowRemoveLastPreset}, frame)) {
            cfg.presetLevels.pop_back();
            changed = true;
            g_presetCsvDirty = true;
        }
        ++nextRow;
    }
    if (RenderActionRow(I18n::T(I18n::TextId::ActionResetPresets), g_editSelection == nextRow,
                        RowHelp{I18n::TextId::HelpRowResetPresets}, frame)) {
        cfg.presetLevels = {64, 128, 192, 255};
        changed = true;
        g_presetCsvDirty = true;
        SetStatusMessage(I18n::T(I18n::TextId::StatusPresetsReset));
    }

    // Quick CSV editing stays mouse-only (keyboard typing is not part of nav).
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted(I18n::T(I18n::TextId::LabelRawCsv));
    ImGui::InputText(I18n::T(I18n::TextId::InputRawCsv), g_presetCsvBuffer, sizeof(g_presetCsvBuffer));
    const bool csvHovered = ImGui::IsItemHovered();
    ImGui::SameLine();
    if (ImGui::Button(I18n::T(I18n::TextId::ButtonApplyCsv))) {
        std::vector<uint8_t> parsed = ParseCsvLevels(g_presetCsvBuffer);
        if (!parsed.empty()) {
            cfg.presetLevels = std::move(parsed);
            changed = true;
            g_presetCsvDirty = true;
            SetStatusMessage(I18n::T(I18n::TextId::StatusCsvApplied));
        } else {
            SetStatusMessage(I18n::T(I18n::TextId::StatusCsvInvalid));
        }
    }
    // The CSV field and its Apply button both describe the raw CSV row.
    if (csvHovered || ImGui::IsItemHovered()) {
        RegisterRowHelp(I18n::T(I18n::TextId::LabelRawCsv),
                        RowHelp{I18n::TextId::HelpRowRawCsv}, false, true);
    }
}

void RenderOverlayEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::Overlay)]));

    constexpr int rowCount = 7;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderToggleRow(I18n::T(I18n::TextId::RowShowOverlay), &cfg.showOverlay, g_editSelection == 0,
                        RowHelp{I18n::TextId::HelpRowShowOverlay}, frame)) {
        changed = true;
    }

    constexpr I18n::TextId kSkinIds[4] = {
        I18n::TextId::SkinLinearBar,
        I18n::TextId::SkinDialGauge,
        I18n::TextId::SkinRallyArc,
        I18n::TextId::SkinMinimalBadge
    };
    const char* skinItems[4] = {};
    BuildLocalizedItems(kSkinIds, IM_ARRAYSIZE(kSkinIds), skinItems);
    int skinIdx = static_cast<int>(cfg.skin);
    if (RenderCycleRow(I18n::T(I18n::TextId::RowSkin), &skinIdx, skinItems, IM_ARRAYSIZE(skinItems),
                       g_editSelection == 1,
                       RowHelp{I18n::TextId::HelpRowSkin, kSkinValueEffectIds, 4}, frame)) {
        cfg.skin = static_cast<OverlaySkin>(skinIdx);
        changed = true;
    }

    float positionX = cfg.positionX;
    if (RenderSliderRow(I18n::T(I18n::TextId::RowPositionX), &positionX, 0.0f, 7680.0f, "%.1f", 10.0f,
                        g_editSelection == 2, RowHelp{I18n::TextId::HelpRowPositionX}, frame)) {
        cfg.positionX = positionX;
        changed = true;
    }
    float positionY = cfg.positionY;
    if (RenderSliderRow(I18n::T(I18n::TextId::RowPositionY), &positionY, 0.0f, 7680.0f, "%.1f", 10.0f,
                        g_editSelection == 3, RowHelp{I18n::TextId::HelpRowPositionY}, frame)) {
        cfg.positionY = positionY;
        changed = true;
    }

    if (RenderSliderRow(I18n::T(I18n::TextId::RowScale), &cfg.scale, 0.5f, 2.0f, "%.2fx", 0.05f,
                        g_editSelection == 4, RowHelp{I18n::TextId::HelpRowScale}, frame)) {
        changed = true;
    }
    if (RenderSliderRow(I18n::T(I18n::TextId::RowAlpha), &cfg.alpha, 0.1f, 1.0f, "%.2f", 0.05f,
                        g_editSelection == 5, RowHelp{I18n::TextId::HelpRowAlpha}, frame)) {
        changed = true;
    }

    // Unit items are numeric/format tokens and stay language-neutral.
    const char* unitItems[] = {
        "0-255 (RAW)",
        "0-100%"
    };
    int unitsIdx = static_cast<int>(cfg.units);
    if (RenderCycleRow(I18n::T(I18n::TextId::RowUnits), &unitsIdx, unitItems, IM_ARRAYSIZE(unitItems),
                       g_editSelection == 6,
                       RowHelp{I18n::TextId::HelpRowUnits, kUnitsValueEffectIds, 2}, frame)) {
        cfg.units = static_cast<OverlayUnits>(unitsIdx);
        changed = true;
    }
}

void RenderHotkeysEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::Hotkeys)]));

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
    if (RenderCycleRow(I18n::T(I18n::TextId::RowToggleMenuKey), &toggleIdx, kFunctionKeyLabels, 12,
                       g_editSelection == 0,
                       RowHelp{I18n::TextId::HelpRowToggleMenuKey, kMenuKeyValueEffectIds, 1}, frame)) {
        cfg.toggleMenuKey = kFunctionKeyCodes[toggleIdx];
        changed = true;
        SetStatusMessage(std::string(I18n::T(I18n::TextId::StatusMenuToggleKeySet)) + " " +
                         FormatVirtualKeyName(cfg.toggleMenuKey));
    }

    RenderKeyPickerRow(
        I18n::T(I18n::TextId::RowKillSwitch),
        KeyBindTarget::EmergencyDisengage,
        cfg.emergencyDisengageKey,
        true,
        I18n::T(I18n::TextId::TipKillSwitch),
        g_editSelection == 1,
        RowHelp{I18n::TextId::HelpRowKillSwitch},
        frame
    );
}

void RenderAdvancedLimitsEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::AdvancedLimits)]));

    constexpr int rowCount = 2;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderIntSliderRow(I18n::T(I18n::TextId::RowTriggerThreshold), &cfg.triggerThreshold,
                           0, 254, "%d", 5, g_editSelection == 0,
                           RowHelp{I18n::TextId::HelpRowTriggerThreshold}, frame)) {
        changed = true;
    }

    int throttleLimitPercent = std::clamp(
        static_cast<int>(std::lround(
            static_cast<float>(cfg.maxGas) * 100.0f / kGasOutputRange)),
        1,
        100);
    if (RenderIntSliderRow(I18n::T(I18n::TextId::RowMaxThrottle), &throttleLimitPercent, 1, 100, "%d%%", 1,
                           g_editSelection == 1, RowHelp{I18n::TextId::HelpRowMaxThrottle}, frame)) {
        cfg.maxGas = std::max(
            1,
            static_cast<int>(std::lround(
                static_cast<float>(throttleLimitPercent) *
                kGasOutputRange / 100.0f)));
        changed = true;
    }
}

void RenderLanguageEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::Language)]));

    constexpr int rowCount = 1;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    // Language names are shown in their own language regardless of the current
    // UI language, so both options are always recognizable.
    const char* languageItems[static_cast<int>(I18n::Language::Count)] = {
        I18n::LanguageNativeName(I18n::Language::English),
        I18n::LanguageNativeName(I18n::Language::Russian)
    };
    int languageIdx = static_cast<int>(cfg.language);
    if (RenderCycleRow(I18n::T(I18n::TextId::MainLanguage), &languageIdx, languageItems,
                       IM_ARRAYSIZE(languageItems), true,
                       RowHelp{I18n::TextId::HelpRowLanguage, kLanguageValueEffectIds, 2}, frame)) {
        cfg.language = static_cast<I18n::Language>(languageIdx);
        changed = true;
        // Apply immediately: the whole menu re-renders in the new language and
        // the choice is persisted through the normal config save path.
        I18n::SetLanguage(cfg.language);
        SetStatusMessage(I18n::T(I18n::TextId::StatusLanguageSet));
    }
}

void RenderSystemEdit(ConfigData& cfg, bool& changed, const NavFrame& frame) {
    (void)cfg;
    (void)changed;
    RenderEditScreenHeader(I18n::T(kMainItemTextIds[static_cast<int>(MainItem::System)]));

    constexpr int rowCount = 4;
    if (NavVerticalMoved(frame)) {
        MoveSelection(g_editSelection, rowCount, frame);
    }
    g_editSelection = std::clamp(g_editSelection, 0, rowCount - 1);

    if (RenderActionRow(I18n::T(I18n::TextId::ActionResetThrottle), g_editSelection == 0,
                        RowHelp{I18n::TextId::HelpRowResetThrottle}, frame)) {
        InputHook::EmergencyReset();
        SetStatusMessage(I18n::T(I18n::TextId::StatusThrottleReset));
        LogMsg("INFO", "Throttle register manually reset to 0.");
    }
    if (RenderActionRow(I18n::T(I18n::TextId::ActionRestoreDefaults), g_editSelection == 1,
                        RowHelp{I18n::TextId::HelpRowRestoreDefaults}, frame)) {
        ConfigManager::Instance().RestoreDefaults();
        g_presetCsvDirty = true;
        SetStatusMessage(I18n::T(I18n::TextId::StatusDefaultsRestored));
        LogMsg("INFO", "Configuration restored to default values.");
    }

    ImGui::PushStyleColor(ImGuiCol_Button, kColorDanger);
    if (RenderActionRow(I18n::T(I18n::TextId::ActionEmergencyDisengage), g_editSelection == 2,
                        RowHelp{I18n::TextId::HelpRowEmergencyDisengage}, frame)) {
        InputHook::EmergencyReset();
        SetStatusMessage(I18n::T(I18n::TextId::StatusEmergencyDisengage));
        LogMsg("INFO", "Emergency disengage button pressed.");
    }
    ImGui::PopStyleColor();

    if (RenderActionRow(I18n::T(I18n::TextId::ActionSaveConfig), g_editSelection == 3,
                        RowHelp{I18n::TextId::HelpRowSaveConfig}, frame)) {
        if (ConfigManager::Instance().SaveConfig()) {
            SetStatusMessage(I18n::T(I18n::TextId::StatusConfigSaved));
            LogMsg("INFO", "Configuration saved to SmoothGas.ini.");
        } else {
            const std::string err = ConfigManager::Instance().GetLastError();
            SetStatusMessage(std::string(I18n::T(I18n::TextId::StatusSaveFailed)) + " " + err);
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
        case MainItem::Language:
            RenderLanguageEdit(cfg, changed, frame);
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

    // Keep the translation layer in sync with the persisted language so the
    // whole menu renders in the configured language (English by default).
    I18n::SetLanguage(cfg.language);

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
            // Screen change: the help panel starts fresh.
            HelpPanel::Reset();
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
    if (!ImGui::Begin(I18n::T(I18n::TextId::WindowTitle), &windowOpen, ImGuiWindowFlags_NoCollapse)) {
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

    // Per-frame help candidates: rows register hover/focus while they render.
    g_helpHoverValid = false;
    g_helpFocusValid = false;

    bool changed = false;
    if (g_screen == MenuScreen::Edit) {
        RenderEditScreen(cfg, changed, frame);
    } else {
        RenderMainScreen(frame);
    }

    // Resolve the help-panel description: the hovered row wins, then the
    // keyboard-focused row, then the section's general description. Cycle
    // rows append the effect text of the currently selected value.
    const int sectionIndex =
        std::clamp(g_mainSelection, 0, static_cast<int>(MainItem::Count) - 1);
    const HelpCandidate* winner =
        g_helpHoverValid ? &g_helpHover
                         : (g_helpFocusValid ? &g_helpFocus : nullptr);
    std::string helpTitle;
    I18n::TextId helpRowId = I18n::TextId::Count;
    I18n::TextId helpValueId = I18n::TextId::Count;
    if (winner != nullptr) {
        helpTitle = winner->title;
        helpRowId = winner->rowId;
        helpValueId = winner->valueId;
    } else {
        helpTitle = I18n::T(kMainItemTextIds[sectionIndex]);
        helpRowId = kMainHelpIds[sectionIndex];
    }
    std::string helpBody =
        (helpRowId != I18n::TextId::Count) ? I18n::T(helpRowId) : std::string();
    if (helpValueId != I18n::TextId::Count) {
        if (!helpBody.empty()) {
            helpBody += "\n\n";
        }
        helpBody += I18n::T(helpValueId);
    }
    HelpPanel::SetContent(helpTitle, helpBody);

    if (changed) {
        ConfigManager::Instance().Update([&](ConfigData& target) {
            target = cfg;
        });
    }

    ImGui::End();
    ImGui::PopStyleVar(2);

    // Help panel renders after the menu window so it can anchor to the
    // menu's live position and size.
    HelpPanel::Render();
}

}  // namespace SmoothGas::TrainerMenu
