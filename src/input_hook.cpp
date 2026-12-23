#include "input_hook.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <xinput.h>
#include <tlhelp32.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

#include "MinHook.h"
#include "config.h"
#include "gameinput_state.h"

namespace SmoothGas::InputHook {
namespace {

// Layout of the undocumented XInputGetStateEx (ordinal 100) state struct.
struct XInputStateEx {
    DWORD dwPacketNumber;
    XINPUT_GAMEPAD Gamepad;
    DWORD dwPaddingReserved;
};

using FnXInputGetState = DWORD(WINAPI*)(DWORD dwUserIndex, XINPUT_STATE* pState);
using FnXInputGetStateEx = DWORD(WINAPI*)(DWORD dwUserIndex, XInputStateEx* pState);
using FnGameInputCreate = HRESULT(WINAPI*)(void** gameInput);
using FnGameInputGetCurrentReading =
    HRESULT(STDMETHODCALLTYPE*)(void* self, uint32_t inputKind, void* device, void** reading);
using FnGameInputGetGamepadState =
    bool(STDMETHODCALLTYPE*)(void* self, GameInputGamepadStateAbi* state);
using FnGetAsyncKeyState = SHORT(WINAPI*)(int);
using FnGetKeyState = SHORT(WINAPI*)(int);
using FnGetRawInputData =
    UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, UINT*, UINT);

constexpr std::array<const wchar_t*, 3> kXInputDllNames = {
    L"xinput1_4.dll",
    L"xinput1_3.dll",
    L"xinput9_1_0.dll"
};

constexpr std::array<const char*, 3> kXInputDllLogs = {
    "xinput1_4.dll",
    "xinput1_3.dll",
    "xinput9_1_0.dll"
};

constexpr std::size_t kMaxDllSlots = kXInputDllNames.size();
constexpr WORD kOrdinalXInputGetStateEx = 100;
constexpr WORD kOrdinalGameInputCreate = 1;
// GameInput v0 SDK interface ordering: GetCurrentReading is slot 4 and
// IGameInputReading::GetGamepadState is slot 22.
constexpr std::size_t kGameInputGetCurrentReadingVtableIndex = 4;
constexpr std::size_t kGameInputReadingGetGamepadStateVtableIndex = 22;

struct HookSlot {
    const wchar_t* dllName = nullptr;
    const char* dllLogName = nullptr;
    void* targetGetState = nullptr;
    void* targetGetStateEx = nullptr;
    FnXInputGetState origGetState = nullptr;
    FnXInputGetStateEx origGetStateEx = nullptr;
    bool getStateHooked = false;
    bool getStateExHooked = false;
};

std::mutex g_hookMutex;
std::mutex g_gameInputHookMutex;
std::mutex g_backendMutex;
std::array<HookSlot, kMaxDllSlots> g_slots{};
bool g_minHookInitializedByUs = false;
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_menuOpen{false};
std::atomic<DWORD> g_activeUserIndex{0};
std::atomic<bool> g_gameInputActive{false};
std::atomic<bool> g_xinputProcessedAny{false};
std::atomic<bool> g_skipFirstGameInputState{false};
std::atomic<bool> g_loggedXInputOutput{false};
std::atomic<bool> g_loggedGameInputOutput{false};
std::atomic<bool> g_loggedGameInputAttach{false};
std::atomic<bool> g_loggedGameInputWarning{false};
std::atomic<bool> g_loggedPassthrough{false};
std::atomic<bool> g_loggedAsyncKeyIsolation{false};
std::atomic<bool> g_loggedKeyStateIsolation{false};
std::atomic<bool> g_loggedRawInputIsolation{false};
std::atomic<bool> g_loggedXInputIsolation{false};
std::atomic<bool> g_loggedGameInputIsolation{false};
HANDLE g_gameInputWatchStopEvent = nullptr;
HANDLE g_gameInputWatchThread = nullptr;
HMODULE g_gameInputModuleAttempted = nullptr;
void* g_gameInputCreateTarget = nullptr;
void* g_gameInputImportAttemptedTarget = nullptr;
void* g_gameInputGetCurrentReadingTarget = nullptr;
void* g_gameInputGetGamepadStateTarget = nullptr;
FnGameInputCreate g_origGameInputCreate = nullptr;
FnGameInputGetCurrentReading g_origGameInputGetCurrentReading = nullptr;
FnGameInputGetGamepadState g_origGameInputGetGamepadState = nullptr;
bool g_gameInputCreateHooked = false;
bool g_gameInputGetCurrentReadingHooked = false;
bool g_gameInputGetGamepadStateHooked = false;
FnGetAsyncKeyState g_origGetAsyncKeyState = nullptr;
FnGetKeyState g_origGetKeyState = nullptr;
FnGetRawInputData g_origGetRawInputData = nullptr;
void* g_getAsyncKeyStateTarget = nullptr;
void* g_getKeyStateTarget = nullptr;
void* g_getRawInputDataTarget = nullptr;
bool g_getAsyncKeyStateHooked = false;
bool g_getKeyStateHooked = false;
bool g_getRawInputDataHooked = false;
LogCallback g_logger;
GasLogicStateMachine g_stateMachine;

thread_local bool t_inXInputHook = false;
thread_local bool t_inGameInputHook = false;
thread_local bool t_trustedKeyState = false;

bool TryHookGameInputModule(HMODULE hMod);
bool TryHookGameInputImport();
bool InstallHookOnTarget(void* target, void* detour, void** original, const char* label);
SHORT RealGetAsyncKeyState(int vk) noexcept;
SHORT RealGetKeyState(int vk) noexcept;
HRESULT WINAPI DetourGameInputCreate(void** gameInput);
HRESULT STDMETHODCALLTYPE DetourGameInputGetCurrentReading(
    void* self,
    uint32_t inputKind,
    void* device,
    void** reading
);
bool STDMETHODCALLTYPE DetourGameInputGetGamepadState(
    void* self,
    GameInputGamepadStateAbi* state
);

void LogMsg(const char* level, const std::string& message) {
    LogCallback cb;
    {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        cb = g_logger;
    }
    if (cb) {
        cb(level, message);
    }
}

void LogGameInputWarningOnce(const std::string& message) {
    if (!g_loggedGameInputWarning.exchange(true, std::memory_order_acq_rel)) {
        LogMsg("WARN", message);
    }
}

// ---------------------------------------------------------------------------
// Keyboard input isolation (user32)
//
// Blocking WndProc messages is not enough: the game can poll GetAsyncKeyState
// / GetKeyState directly (user32), which bypasses the window procedure, and it
// can drain raw input via GetRawInputData. These detours deliver neutral
// (zeroed) key state to the game while the trainer menu is open, except on
// threads marked as trusted key-state consumers (the mod's own ImGui sampling
// via BeginTrustedKeyState/EndTrustedKeyState), so isolation never blinds the
// menu itself.
// ---------------------------------------------------------------------------

SHORT WINAPI DetourGetAsyncKeyState(int vk) {
    if (g_menuOpen.load(std::memory_order_acquire) && !t_trustedKeyState) {
        if (!g_loggedAsyncKeyIsolation.exchange(true, std::memory_order_acq_rel)) {
            LogMsg("INFO", "Trainer menu open: GetAsyncKeyState delivers neutral key state to the game.");
        }
        return 0;
    }
    if (g_getAsyncKeyStateHooked && g_origGetAsyncKeyState != nullptr) {
        return g_origGetAsyncKeyState(vk);
    }
    return ::GetAsyncKeyState(vk);
}

SHORT WINAPI DetourGetKeyState(int vk) {
    if (g_menuOpen.load(std::memory_order_acquire) && !t_trustedKeyState) {
        if (!g_loggedKeyStateIsolation.exchange(true, std::memory_order_acq_rel)) {
            LogMsg("INFO", "Trainer menu open: GetKeyState delivers neutral key state to the game.");
        }
        return 0;
    }
    if (g_getKeyStateHooked && g_origGetKeyState != nullptr) {
        return g_origGetKeyState(vk);
    }
    return ::GetKeyState(vk);
}

UINT WINAPI DetourGetRawInputData(
    HRAWINPUT hRawInput,
    UINT uiCommand,
    LPVOID pData,
    UINT* pcbSize,
    UINT cbSizeHeader
) {
    if (g_menuOpen.load(std::memory_order_acquire) && !t_trustedKeyState) {
        if (!g_loggedRawInputIsolation.exchange(true, std::memory_order_acq_rel)) {
            LogMsg("INFO", "Trainer menu open: GetRawInputData delivers no raw input data to the game.");
        }
        return 0;
    }
    if (g_getRawInputDataHooked && g_origGetRawInputData != nullptr) {
        return g_origGetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    }
    return ::GetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
}

void InstallUser32IsolationHooks() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        user32 = LoadLibraryW(L"user32.dll");
    }
    if (user32 == nullptr) {
        LogMsg("WARN", "user32.dll unavailable; keyboard input isolation inactive while menu is open.");
        return;
    }

    struct User32KeyHook {
        const char* procName;
        void* detour;
        void** original;
        void** target;
        bool* hooked;
    };

    const User32KeyHook hooks[] = {
        {"GetAsyncKeyState",
         reinterpret_cast<void*>(&DetourGetAsyncKeyState),
         reinterpret_cast<void**>(&g_origGetAsyncKeyState),
         &g_getAsyncKeyStateTarget,
         &g_getAsyncKeyStateHooked},
        {"GetKeyState",
         reinterpret_cast<void*>(&DetourGetKeyState),
         reinterpret_cast<void**>(&g_origGetKeyState),
         &g_getKeyStateTarget,
         &g_getKeyStateHooked},
        {"GetRawInputData",
         reinterpret_cast<void*>(&DetourGetRawInputData),
         reinterpret_cast<void**>(&g_origGetRawInputData),
         &g_getRawInputDataTarget,
         &g_getRawInputDataHooked}
    };

    for (const User32KeyHook& hook : hooks) {
        void* target = reinterpret_cast<void*>(GetProcAddress(user32, hook.procName));
        if (target == nullptr) {
            LogMsg("WARN", std::string("user32.dll::") + hook.procName +
                               " not found; isolation for it is inactive.");
            continue;
        }
        const std::string label = std::string("user32.dll::") + hook.procName;
        if (InstallHookOnTarget(
                target, hook.detour, hook.original, label.c_str())) {
            *hook.target = target;
            *hook.hooked = true;
            LogMsg("INFO", "Hooked " + label + " for trainer-menu keyboard isolation.");
        }
    }
}

void RemoveUser32IsolationHooks() {
    if (g_getAsyncKeyStateHooked && g_getAsyncKeyStateTarget != nullptr) {
        MH_DisableHook(g_getAsyncKeyStateTarget);
        MH_RemoveHook(g_getAsyncKeyStateTarget);
    }
    if (g_getKeyStateHooked && g_getKeyStateTarget != nullptr) {
        MH_DisableHook(g_getKeyStateTarget);
        MH_RemoveHook(g_getKeyStateTarget);
    }
    if (g_getRawInputDataHooked && g_getRawInputDataTarget != nullptr) {
        MH_DisableHook(g_getRawInputDataTarget);
        MH_RemoveHook(g_getRawInputDataTarget);
    }
    g_origGetAsyncKeyState = nullptr;
    g_origGetKeyState = nullptr;
    g_origGetRawInputData = nullptr;
    g_getAsyncKeyStateTarget = nullptr;
    g_getKeyStateTarget = nullptr;
    g_getRawInputDataTarget = nullptr;
    g_getAsyncKeyStateHooked = false;
    g_getKeyStateHooked = false;
    g_getRawInputDataHooked = false;
}

SHORT RealGetAsyncKeyState(int vk) noexcept {
    if (g_getAsyncKeyStateHooked && g_origGetAsyncKeyState != nullptr) {
        return g_origGetAsyncKeyState(vk);
    }
    return ::GetAsyncKeyState(vk);
}

SHORT RealGetKeyState(int vk) noexcept {
    if (g_getKeyStateHooked && g_origGetKeyState != nullptr) {
        return g_origGetKeyState(vk);
    }
    return ::GetKeyState(vk);
}

bool IsVirtualKeyDown(uint32_t vk) noexcept {
    if (vk == 0) {
        return false;
    }
    // Sample via the REAL (unhooked) key state: the trainer-menu isolation
    // hooks must never blind the mod's own bound-key / kill-switch checks.
    return (RealGetAsyncKeyState(static_cast<int>(vk & 0xFFu)) & 0x8000) != 0;
}

uint8_t ProcessGasInput(uint8_t rawRightTrigger, uint8_t rawLeftTrigger, const ConfigData& cfg) {
    // Hidden mode: bound keys are never sampled and no cruise logic runs,
    // so double/triple-tap gestures cannot engage. Raw trigger passes through.
    if (!cfg.interceptControl) {
        return rawRightTrigger;
    }

    GasInputFrame frame{};
    frame.rawRightTrigger = rawRightTrigger;
    frame.rawLeftTrigger = rawLeftTrigger;
    frame.primaryGasKeyDown = IsVirtualKeyDown(cfg.gasKeyVirtualCode);
    frame.secondaryGasKeyDown = IsVirtualKeyDown(cfg.secondaryGasKeyVirtualCode);
    frame.brakeKeyDown = IsVirtualKeyDown(cfg.brakeKeyVirtualCode);
    frame.menuOpen = g_menuOpen.load(std::memory_order_acquire);
    frame.killSwitchPressed = IsVirtualKeyDown(cfg.emergencyDisengageKey);
    return g_stateMachine.Update(frame, cfg);
}

void ProcessXInputGamepad(DWORD dwUserIndex, XINPUT_GAMEPAD& gamepad) {
    std::lock_guard<std::mutex> backendLock(g_backendMutex);

    // Menu open: neutralize the gamepad state delivered to the game (buttons,
    // triggers, sticks) so menu gamepad navigation cannot leak into gameplay
    // input. Throttle processing is skipped entirely while the menu is open.
    if (g_menuOpen.load(std::memory_order_acquire)) {
        gamepad.wButtons = 0;
        gamepad.bLeftTrigger = 0;
        gamepad.bRightTrigger = 0;
        gamepad.sThumbLX = 0;
        gamepad.sThumbLY = 0;
        gamepad.sThumbRX = 0;
        gamepad.sThumbRY = 0;
        if (!g_loggedXInputIsolation.exchange(true, std::memory_order_acq_rel)) {
            LogMsg("INFO", "Trainer menu open: XInput gamepad state neutralized for the game.");
        }
        return;
    }

    if (g_gameInputActive.load(std::memory_order_acquire)) {
        return;
    }

    const ConfigData cfg = ConfigManager::Instance().GetSnapshot();

    // Hidden mode: intercept control is disabled, so raw trigger values pass
    // through untouched and no throttle logic runs.
    if (!cfg.interceptControl) {
        if (!g_loggedPassthrough.exchange(true, std::memory_order_acq_rel)) {
            LogMsg("INFO", "InterceptControl disabled; raw input passthrough active (script hidden).");
        }
        return;
    }
    g_loggedPassthrough.store(false, std::memory_order_release);

    // Follow active controller slot automatically if another slot reports trigger input.
    DWORD activeSlot = g_activeUserIndex.load(std::memory_order_acquire);
    const bool hasTriggerActivity =
        static_cast<int>(gamepad.bRightTrigger) > cfg.triggerThreshold ||
        static_cast<int>(gamepad.bLeftTrigger) > cfg.triggerThreshold;
    if (dwUserIndex != activeSlot) {
        if (hasTriggerActivity) {
            g_activeUserIndex.store(dwUserIndex, std::memory_order_release);
            activeSlot = dwUserIndex;
        } else {
            return;
        }
    }

    const uint8_t computedGas = ProcessGasInput(gamepad.bRightTrigger, gamepad.bLeftTrigger, cfg);
    gamepad.bRightTrigger = computedGas;
    g_xinputProcessedAny.store(true, std::memory_order_release);
    if (!g_loggedXInputOutput.exchange(true, std::memory_order_acq_rel)) {
        LogMsg("INFO", "XInputGetState delivered smoothed right trigger=" +
                           std::to_string(static_cast<unsigned>(computedGas)) + "/255.");
    }
}

template <std::size_t SlotIndex>
DWORD WINAPI DetourXInputGetStateImpl(DWORD dwUserIndex, XINPUT_STATE* pState) {
    const FnXInputGetState orig = g_slots[SlotIndex].origGetState;
    if (!orig) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }

    if (t_inXInputHook) {
        return orig(dwUserIndex, pState);
    }

    t_inXInputHook = true;
    const DWORD result = orig(dwUserIndex, pState);
    if (result == ERROR_SUCCESS && pState != nullptr) {
        ProcessXInputGamepad(dwUserIndex, pState->Gamepad);
    }
    t_inXInputHook = false;
    return result;
}

template <std::size_t SlotIndex>
DWORD WINAPI DetourXInputGetStateExImpl(DWORD dwUserIndex, XInputStateEx* pState) {
    const FnXInputGetStateEx orig = g_slots[SlotIndex].origGetStateEx;
    if (!orig) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }

    if (t_inXInputHook) {
        return orig(dwUserIndex, pState);
    }

    t_inXInputHook = true;
    const DWORD result = orig(dwUserIndex, pState);
    if (result == ERROR_SUCCESS && pState != nullptr) {
        ProcessXInputGamepad(dwUserIndex, pState->Gamepad);
    }
    t_inXInputHook = false;
    return result;
}

constexpr std::array<FnXInputGetState, kMaxDllSlots> kGetStateDetours = {
    &DetourXInputGetStateImpl<0>,
    &DetourXInputGetStateImpl<1>,
    &DetourXInputGetStateImpl<2>
};

constexpr std::array<FnXInputGetStateEx, kMaxDllSlots> kGetStateExDetours = {
    &DetourXInputGetStateExImpl<0>,
    &DetourXInputGetStateExImpl<1>,
    &DetourXInputGetStateExImpl<2>
};

bool InstallHookOnTarget(void* target, void* detour, void** original, const char* label) {
    if (!target) {
        return false;
    }
    const MH_STATUS createStatus = MH_CreateHook(target, detour, original);
    if (createStatus != MH_OK) {
        LogMsg("WARN", std::string("MH_CreateHook failed for ") + label +
                           " (status=" + std::to_string(static_cast<int>(createStatus)) + ").");
        return false;
    }
    const MH_STATUS enableStatus = MH_EnableHook(target);
    if (enableStatus != MH_OK) {
        MH_RemoveHook(target);
        LogMsg("WARN", std::string("MH_EnableHook failed for ") + label +
                           " (status=" + std::to_string(static_cast<int>(enableStatus)) + ").");
        return false;
    }
    return true;
}

bool HookVtableMethod(
    void* instance,
    std::size_t methodIndex,
    void* detour,
    void** original,
    void*& target,
    bool& hooked,
    const char* label
) {
    if (instance == nullptr) {
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(instance);
    if (vtable == nullptr || vtable[methodIndex] == nullptr) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_gameInputHookMutex);
    if (hooked) {
        return target == vtable[methodIndex];
    }

    target = vtable[methodIndex];
    if (!InstallHookOnTarget(target, detour, original, label)) {
        target = nullptr;
        return false;
    }
    hooked = true;
    return true;
}

bool HookGameInputReading(void* reading) {
    return HookVtableMethod(
        reading,
        kGameInputReadingGetGamepadStateVtableIndex,
        reinterpret_cast<void*>(&DetourGameInputGetGamepadState),
        reinterpret_cast<void**>(&g_origGameInputGetGamepadState),
        g_gameInputGetGamepadStateTarget,
        g_gameInputGetGamepadStateHooked,
        "GameInput IGameInputReading::GetGamepadState");
}

bool HookGameInputInterface(void* gameInput) {
    return HookVtableMethod(
        gameInput,
        kGameInputGetCurrentReadingVtableIndex,
        reinterpret_cast<void*>(&DetourGameInputGetCurrentReading),
        reinterpret_cast<void**>(&g_origGameInputGetCurrentReading),
        g_gameInputGetCurrentReadingTarget,
        g_gameInputGetCurrentReadingHooked,
        "GameInput IGameInput::GetCurrentReading");
}

HRESULT WINAPI DetourGameInputCreate(void** gameInput) {
    const FnGameInputCreate orig = g_origGameInputCreate;
    if (orig == nullptr) {
        return E_FAIL;
    }

    const HRESULT result = orig(gameInput);
    if (SUCCEEDED(result) && gameInput != nullptr && *gameInput != nullptr) {
        if (HookGameInputInterface(*gameInput)) {
            std::lock_guard<std::mutex> backendLock(g_backendMutex);
            if (!g_gameInputActive.load(std::memory_order_relaxed)) {
                g_skipFirstGameInputState.store(
                    g_xinputProcessedAny.load(std::memory_order_acquire),
                    std::memory_order_release);
                g_gameInputActive.store(true, std::memory_order_release);
            }
            if (!g_loggedGameInputAttach.exchange(true, std::memory_order_acq_rel)) {
                LogMsg("INFO", "GameInput backend attached through GameInputCreate.");
            }
        } else {
            LogGameInputWarningOnce("GameInput interface hook unavailable; retaining XInput fallback.");
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE DetourGameInputGetCurrentReading(
    void* self,
    uint32_t inputKind,
    void* device,
    void** reading
) {
    const FnGameInputGetCurrentReading orig = g_origGameInputGetCurrentReading;
    if (orig == nullptr) {
        return E_FAIL;
    }

    const HRESULT result = orig(self, inputKind, device, reading);
    if (SUCCEEDED(result) && reading != nullptr && *reading != nullptr &&
        !HookGameInputReading(*reading)) {
        g_gameInputActive.store(false, std::memory_order_release);
        LogGameInputWarningOnce("GameInput reading hook unavailable; retaining XInput fallback.");
    }
    return result;
}

bool STDMETHODCALLTYPE DetourGameInputGetGamepadState(
    void* self,
    GameInputGamepadStateAbi* state
) {
    const FnGameInputGetGamepadState orig = g_origGameInputGetGamepadState;
    if (orig == nullptr) {
        return false;
    }

    if (t_inGameInputHook) {
        return orig(self, state);
    }

    // GameInput readings are event snapshots and may keep the same timestamp
    // across many frame polls. Do not cache them: the time-based throttle and
    // keyboard keys sampled outside GameInput must update on each getter call.
    t_inGameInputHook = true;
    const bool result = orig(self, state);
    t_inGameInputHook = false;
    if (!result || state == nullptr) {
        return result;
    }

    // Menu open: neutralize the gamepad state delivered to the game (buttons,
    // triggers, sticks) so menu gamepad navigation cannot leak into gameplay
    // input; throttle processing is skipped while the menu is open.
    if (g_menuOpen.load(std::memory_order_acquire)) {
        state->buttons = 0;
        state->leftTrigger = 0.0f;
        state->rightTrigger = 0.0f;
        state->leftThumbstickX = 0.0f;
        state->leftThumbstickY = 0.0f;
        state->rightThumbstickX = 0.0f;
        state->rightThumbstickY = 0.0f;
        if (!g_loggedGameInputIsolation.exchange(true, std::memory_order_acq_rel)) {
            LogMsg("INFO", "Trainer menu open: GameInput gamepad state neutralized for the game.");
        }
        return result;
    }

    uint8_t outputGas = GameInputTriggerToByte(state->rightTrigger);
    {
        std::lock_guard<std::mutex> backendLock(g_backendMutex);
        if (!g_gameInputActive.load(std::memory_order_acquire)) {
            return result;
        }

        const ConfigData cfg = ConfigManager::Instance().GetSnapshot();
        if (!cfg.interceptControl) {
            if (!g_loggedPassthrough.exchange(true, std::memory_order_acq_rel)) {
                LogMsg("INFO", "InterceptControl disabled; raw input passthrough active (script hidden).");
            }
            return result;
        }
        g_loggedPassthrough.store(false, std::memory_order_release);

        if (!g_skipFirstGameInputState.exchange(false, std::memory_order_acq_rel)) {
            outputGas = ProcessGasInput(
                GameInputTriggerToByte(state->rightTrigger),
                GameInputTriggerToByte(state->leftTrigger),
                cfg);
        }
        ApplyGasToGameInputState(*state, outputGas);
    }

    if (!g_loggedGameInputOutput.exchange(true, std::memory_order_acq_rel)) {
        LogMsg("INFO", "GameInput IGameInputReading::GetGamepadState delivered right trigger=" +
                           std::to_string(outputGas) + "/255.");
    }
    return result;
}

DWORD WINAPI GameInputWatchThreadProc(LPVOID) {
    while (WaitForSingleObject(g_gameInputWatchStopEvent, 25) == WAIT_TIMEOUT) {
        HMODULE module = GetModuleHandleW(L"gameinput.dll");
        if (module != nullptr && TryHookGameInputModule(module)) {
            return 0;
        }
        if (TryHookGameInputImport()) {
            return 0;
        }
    }
    return 0;
}

bool TryHookModule(std::size_t idx, HMODULE hMod) {
    if (!hMod) {
        return false;
    }

    HookSlot& slot = g_slots[idx];
    slot.dllName = kXInputDllNames[idx];
    slot.dllLogName = kXInputDllLogs[idx];

    bool anyHooked = false;

    void* pGetState = reinterpret_cast<void*>(GetProcAddress(hMod, "XInputGetState"));
    if (pGetState != nullptr) {
        const std::string label = std::string(slot.dllLogName) + "::XInputGetState";
        if (InstallHookOnTarget(
                pGetState,
                reinterpret_cast<void*>(kGetStateDetours[idx]),
                reinterpret_cast<void**>(&slot.origGetState),
                label.c_str())) {
            slot.targetGetState = pGetState;
            slot.getStateHooked = true;
            anyHooked = true;
            LogMsg("INFO", "Hooked " + label + ".");
        }
    }

    // XInputGetStateEx is exported by ordinal 100 in xinput1_4.dll and xinput1_3.dll.
    void* pGetStateEx = reinterpret_cast<void*>(
        GetProcAddress(hMod, MAKEINTRESOURCEA(kOrdinalXInputGetStateEx)));
    if (pGetStateEx != nullptr && pGetStateEx != pGetState) {
        const std::string label = std::string(slot.dllLogName) + "::XInputGetStateEx";
        if (InstallHookOnTarget(
                pGetStateEx,
                reinterpret_cast<void*>(kGetStateExDetours[idx]),
                reinterpret_cast<void**>(&slot.origGetStateEx),
                label.c_str())) {
            slot.targetGetStateEx = pGetStateEx;
            slot.getStateExHooked = true;
            anyHooked = true;
            LogMsg("INFO", "Hooked " + label + ".");
        }
    }

    return anyHooked;
}

bool TryHookGameInputModule(HMODULE hMod) {
    if (hMod == nullptr || g_gameInputModuleAttempted == hMod) {
        return g_gameInputCreateHooked;
    }
    g_gameInputModuleAttempted = hMod;

    void* create = reinterpret_cast<void*>(
        GetProcAddress(hMod, MAKEINTRESOURCEA(kOrdinalGameInputCreate)));
    if (create == nullptr) {
        create = reinterpret_cast<void*>(GetProcAddress(hMod, "GameInputCreate"));
    }
    if (create == nullptr) {
        LogMsg("WARN", "gameinput.dll is loaded but GameInputCreate was not found; keeping XInput fallback.");
        return false;
    }

    std::lock_guard<std::mutex> lock(g_gameInputHookMutex);
    if (g_gameInputCreateHooked) {
        return true;
    }
    g_gameInputCreateTarget = create;
    if (!InstallHookOnTarget(
            create,
            reinterpret_cast<void*>(&DetourGameInputCreate),
            reinterpret_cast<void**>(&g_origGameInputCreate),
            "gameinput.dll::GameInputCreate")) {
        g_gameInputCreateTarget = nullptr;
        return false;
    }
    g_gameInputCreateHooked = true;
    LogMsg("INFO", "Hooked gameinput.dll::GameInputCreate.");
    return true;
}

bool IsExecutableAddress(const void* address) {
    MEMORY_BASIC_INFORMATION memoryInfo{};
    if (address == nullptr || VirtualQuery(address, &memoryInfo, sizeof(memoryInfo)) == 0 ||
        memoryInfo.State != MEM_COMMIT) {
        return false;
    }
    const DWORD protection = memoryInfo.Protect & 0xFFu;
    return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

bool EqualsAsciiIgnoreCase(const char* lhs, const char* rhs, std::size_t maxLength) {
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    for (std::size_t i = 0; i < maxLength; ++i) {
        const unsigned char leftChar = static_cast<unsigned char>(lhs[i]);
        const unsigned char rightChar = static_cast<unsigned char>(rhs[i]);
        if (std::tolower(leftChar) != std::tolower(rightChar)) {
            return false;
        }
        if (leftChar == '\0') {
            return true;
        }
    }
    return false;
}

void* FindGameInputCreateInDescriptor(
    const uint8_t* base,
    DWORD imageSize,
    const IMAGE_IMPORT_DESCRIPTOR& descriptor
) {
    if (descriptor.Name == 0 || descriptor.Name >= imageSize ||
        descriptor.OriginalFirstThunk == 0 || descriptor.FirstThunk == 0 ||
        descriptor.OriginalFirstThunk >= imageSize || descriptor.FirstThunk >= imageSize ||
        !EqualsAsciiIgnoreCase(
            reinterpret_cast<const char*>(base + descriptor.Name),
            "gameinput.dll",
            imageSize - descriptor.Name)) {
        return nullptr;
    }

    const auto* lookup = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
        base + descriptor.OriginalFirstThunk);
    const auto* addressTable = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
        base + descriptor.FirstThunk);
    const std::size_t thunkLimit = std::min(
        (imageSize - descriptor.OriginalFirstThunk) / sizeof(IMAGE_THUNK_DATA64),
        (imageSize - descriptor.FirstThunk) / sizeof(IMAGE_THUNK_DATA64));
    for (std::size_t thunkIndex = 0;
         thunkIndex < thunkLimit && lookup[thunkIndex].u1.AddressOfData != 0;
         ++thunkIndex) {
        const IMAGE_THUNK_DATA64& entry = lookup[thunkIndex];
        if (!IMAGE_SNAP_BY_ORDINAL64(entry.u1.Ordinal) ||
            IMAGE_ORDINAL64(entry.u1.Ordinal) != kOrdinalGameInputCreate) {
            continue;
        }

        void* target = reinterpret_cast<void*>(addressTable[thunkIndex].u1.Function);
        if (IsExecutableAddress(target)) {
            return target;
        }
    }
    return nullptr;
}

void* FindGameInputCreateImport(HMODULE module) {
    if (module == nullptr) {
        return nullptr;
    }

    const auto* base = reinterpret_cast<const uint8_t*>(module);
    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE || dosHeader->e_lfanew <= 0) {
        return nullptr;
    }

    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dosHeader->e_lfanew);
    if (ntHeaders->Signature != IMAGE_NT_SIGNATURE ||
        ntHeaders->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return nullptr;
    }

    const DWORD imageSize = ntHeaders->OptionalHeader.SizeOfImage;
    const IMAGE_DATA_DIRECTORY imports =
        ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (imports.VirtualAddress == 0 || imports.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) ||
        imports.VirtualAddress > imageSize || imports.Size > imageSize - imports.VirtualAddress) {
        return nullptr;
    }

    const auto* descriptors = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
        base + imports.VirtualAddress);
    const std::size_t descriptorCount = imports.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (std::size_t i = 0; i < descriptorCount && descriptors[i].Name != 0; ++i) {
        void* target = FindGameInputCreateInDescriptor(base, imageSize, descriptors[i]);
        if (target != nullptr) {
            return target;
        }
    }

    // VODKA points the prepared image's import directory at the empty
    // terminator while retaining the original descriptors immediately before it.
    if (descriptors[0].Name == 0 && imports.VirtualAddress >= sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        DWORD cursor = imports.VirtualAddress;
        for (std::size_t i = 0; i < 512 && cursor >= sizeof(IMAGE_IMPORT_DESCRIPTOR); ++i) {
            cursor -= sizeof(IMAGE_IMPORT_DESCRIPTOR);
            const auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
                base + cursor);
            if (descriptor->Name == 0 || descriptor->Name >= imageSize ||
                descriptor->FirstThunk == 0 || descriptor->FirstThunk >= imageSize) {
                break;
            }
            void* target = FindGameInputCreateInDescriptor(base, imageSize, *descriptor);
            if (target != nullptr) {
                return target;
            }
        }
    }
    return nullptr;
}

bool TryHookGameInputImport() {
    if (g_gameInputCreateHooked) {
        return true;
    }
    const HANDLE snapshot = CreateToolhelp32Snapshot(
        TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) {
        return false;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool hooked = false;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            void* target = FindGameInputCreateImport(entry.hModule);
            if (target == nullptr) {
                continue;
            }

            std::lock_guard<std::mutex> lock(g_gameInputHookMutex);
            if (g_gameInputCreateHooked) {
                hooked = true;
                break;
            }
            if (g_gameInputImportAttemptedTarget == target) {
                break;
            }
            g_gameInputImportAttemptedTarget = target;
            g_gameInputCreateTarget = target;
            if (InstallHookOnTarget(
                    target,
                    reinterpret_cast<void*>(&DetourGameInputCreate),
                    reinterpret_cast<void**>(&g_origGameInputCreate),
                    "GameInputCreate import")) {
                g_gameInputCreateHooked = true;
                hooked = true;
                LogMsg("INFO", "Hooked GameInputCreate from a gameinput.dll import.");
            } else {
                g_gameInputCreateTarget = nullptr;
            }
            break;
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return hooked;
}

}  // namespace

bool Initialize(LogCallback logger) {
    {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        g_logger = std::move(logger);
    }

    if (g_initialized.load(std::memory_order_acquire)) {
        return true;
    }

    g_gameInputActive.store(false, std::memory_order_release);
    g_xinputProcessedAny.store(false, std::memory_order_release);
    g_skipFirstGameInputState.store(false, std::memory_order_release);
    g_loggedXInputOutput.store(false, std::memory_order_release);
    g_loggedGameInputOutput.store(false, std::memory_order_release);
    g_loggedGameInputAttach.store(false, std::memory_order_release);
    g_loggedGameInputWarning.store(false, std::memory_order_release);
    g_gameInputModuleAttempted = nullptr;
    g_gameInputImportAttemptedTarget = nullptr;
    const MH_STATUS mhStatus = MH_Initialize();
    if (mhStatus == MH_OK) {
        g_minHookInitializedByUs = true;
    } else if (mhStatus == MH_ERROR_ALREADY_INITIALIZED) {
        g_minHookInitializedByUs = false;
    } else {
        LogMsg("ERROR", "MH_Initialize failed (status=" +
                            std::to_string(static_cast<int>(mhStatus)) + ").");
        return false;
    }

    g_slots = {};
    int hookedModules = 0;

    // First pass: hook any XInput DLLs already loaded in the host process.
    for (std::size_t i = 0; i < kMaxDllSlots; ++i) {
        HMODULE hMod = GetModuleHandleW(kXInputDllNames[i]);
        if (hMod != nullptr && TryHookModule(i, hMod)) {
            ++hookedModules;
        }
    }

    // Second pass: if no XInput DLL is loaded yet, preload in priority order (1_4 -> 1_3 -> 9_1_0).
    if (hookedModules == 0) {
        for (std::size_t i = 0; i < kMaxDllSlots; ++i) {
            HMODULE hMod = LoadLibraryW(kXInputDllNames[i]);
            if (hMod != nullptr && TryHookModule(i, hMod)) {
                ++hookedModules;
                break;
            }
        }
    }

    // Keyboard isolation for the trainer menu (user32 key-state polling).
    InstallUser32IsolationHooks();

    bool gameInputCreateHooked =
        TryHookGameInputModule(GetModuleHandleW(L"gameinput.dll"));
    if (!gameInputCreateHooked) {
        gameInputCreateHooked = TryHookGameInputImport();
    }
    bool gameInputWatcherStarted = false;

    if (!gameInputCreateHooked) {
        g_gameInputWatchStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_gameInputWatchStopEvent != nullptr) {
            g_gameInputWatchThread = CreateThread(
                nullptr, 0, &GameInputWatchThreadProc, nullptr, 0, nullptr);
            if (g_gameInputWatchThread == nullptr) {
                CloseHandle(g_gameInputWatchStopEvent);
                g_gameInputWatchStopEvent = nullptr;
                LogMsg("WARN", "Could not start GameInput module watcher; XInput fallback remains active.");
            } else {
                gameInputWatcherStarted = true;
            }
        } else {
            LogMsg("WARN", "Could not create GameInput watcher event; XInput fallback remains active.");
        }
    }

    g_initialized.store(true, std::memory_order_release);
    LogMsg("INFO", "Input hooks initialized (" + std::to_string(hookedModules) +
                       " XInput module(s); GameInput " +
                       (gameInputCreateHooked ? "factory hooked" :
                        gameInputWatcherStarted ? "module watcher active" :
                                                  "unavailable; XInput fallback retained") + ").");
    if (hookedModules == 0 && !gameInputCreateHooked) {
        LogMsg("WARN", gameInputWatcherStarted
            ? "No input API is hooked yet; waiting for gameinput.dll while preserving normal startup."
            : "No input API is hooked; normal startup remains unaffected.");
    }
    return true;
}

void Shutdown() {
    if (!g_initialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (g_gameInputWatchStopEvent != nullptr) {
        SetEvent(g_gameInputWatchStopEvent);
    }
    if (g_gameInputWatchThread != nullptr) {
        WaitForSingleObject(g_gameInputWatchThread, INFINITE);
        CloseHandle(g_gameInputWatchThread);
        g_gameInputWatchThread = nullptr;
    }
    if (g_gameInputWatchStopEvent != nullptr) {
        CloseHandle(g_gameInputWatchStopEvent);
        g_gameInputWatchStopEvent = nullptr;
    }

    g_gameInputActive.store(false, std::memory_order_release);
    g_stateMachine.EmergencyReset();

    RemoveUser32IsolationHooks();

    if (g_gameInputGetGamepadStateHooked && g_gameInputGetGamepadStateTarget != nullptr) {
        MH_DisableHook(g_gameInputGetGamepadStateTarget);
        MH_RemoveHook(g_gameInputGetGamepadStateTarget);
    }
    if (g_gameInputGetCurrentReadingHooked && g_gameInputGetCurrentReadingTarget != nullptr) {
        MH_DisableHook(g_gameInputGetCurrentReadingTarget);
        MH_RemoveHook(g_gameInputGetCurrentReadingTarget);
    }
    if (g_gameInputCreateHooked && g_gameInputCreateTarget != nullptr) {
        MH_DisableHook(g_gameInputCreateTarget);
        MH_RemoveHook(g_gameInputCreateTarget);
    }
    g_gameInputGetGamepadStateTarget = nullptr;
    g_gameInputGetCurrentReadingTarget = nullptr;
    g_gameInputCreateTarget = nullptr;
    g_origGameInputGetGamepadState = nullptr;
    g_origGameInputGetCurrentReading = nullptr;
    g_origGameInputCreate = nullptr;
    g_gameInputGetGamepadStateHooked = false;
    g_gameInputGetCurrentReadingHooked = false;
    g_gameInputCreateHooked = false;
    g_gameInputModuleAttempted = nullptr;
    g_gameInputImportAttemptedTarget = nullptr;

    for (HookSlot& slot : g_slots) {
        if (slot.getStateHooked && slot.targetGetState != nullptr) {
            MH_DisableHook(slot.targetGetState);
            MH_RemoveHook(slot.targetGetState);
        }
        if (slot.getStateExHooked && slot.targetGetStateEx != nullptr) {
            MH_DisableHook(slot.targetGetStateEx);
            MH_RemoveHook(slot.targetGetStateEx);
        }
        slot = HookSlot{};
    }

    if (g_minHookInitializedByUs) {
        MH_Uninitialize();
        g_minHookInitializedByUs = false;
    }

    LogMsg("INFO", "Input hooking module shut down cleanly.");
}

bool IsInitialized() noexcept {
    return g_initialized.load(std::memory_order_acquire);
}

GasLogicStateMachine& GetStateMachine() noexcept {
    return g_stateMachine;
}

void SetMenuOpen(bool open) noexcept {
    g_menuOpen.store(open, std::memory_order_release);
    if (!open) {
        // Re-arm the one-shot isolation log lines for the next menu session.
        g_loggedAsyncKeyIsolation.store(false, std::memory_order_release);
        g_loggedKeyStateIsolation.store(false, std::memory_order_release);
        g_loggedRawInputIsolation.store(false, std::memory_order_release);
        g_loggedXInputIsolation.store(false, std::memory_order_release);
        g_loggedGameInputIsolation.store(false, std::memory_order_release);
    }
}

bool IsMenuOpen() noexcept {
    return g_menuOpen.load(std::memory_order_acquire);
}

void NotifyFocusLost() noexcept {
    g_stateMachine.OnFocusLost();
}

void EmergencyReset() noexcept {
    g_stateMachine.EmergencyReset();
}

SHORT ReadRealGetAsyncKeyState(int vk) noexcept {
    return RealGetAsyncKeyState(vk);
}

SHORT ReadRealGetKeyState(int vk) noexcept {
    return RealGetKeyState(vk);
}

DWORD ReadRealXInputGetState(DWORD dwUserIndex, XINPUT_STATE* pState) noexcept {
    // Prefer the original (unhooked) pointer saved by MH_CreateHook.
    for (const HookSlot& slot : g_slots) {
        if (slot.getStateHooked && slot.origGetState != nullptr) {
            return slot.origGetState(dwUserIndex, pState);
        }
    }

    // No XInput hook was installed: resolve the real export dynamically.
    // Safe because XInput hooking happens once during Initialize(), before the
    // menu can ever open.
    static FnXInputGetState cached = nullptr;
    if (cached == nullptr) {
        for (const wchar_t* dllName : kXInputDllNames) {
            HMODULE module = GetModuleHandleW(dllName);
            if (module == nullptr) {
                module = LoadLibraryW(dllName);
            }
            if (module == nullptr) {
                continue;
            }
            const FARPROC fn = GetProcAddress(module, "XInputGetState");
            if (fn != nullptr) {
                cached = reinterpret_cast<FnXInputGetState>(fn);
                break;
            }
        }
    }
    if (cached == nullptr) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    return cached(dwUserIndex, pState);
}

void BeginTrustedKeyState() noexcept {
    t_trustedKeyState = true;
}

void EndTrustedKeyState() noexcept {
    t_trustedKeyState = false;
}

}  // namespace SmoothGas::InputHook
