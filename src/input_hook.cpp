#include "input_hook.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <xinput.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

#include "MinHook.h"
#include "config.h"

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
std::array<HookSlot, kMaxDllSlots> g_slots{};
bool g_minHookInitializedByUs = false;
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_menuOpen{false};
std::atomic<DWORD> g_activeUserIndex{0};
LogCallback g_logger;
GasLogicStateMachine g_stateMachine;

thread_local bool t_inXInputHook = false;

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

bool IsVirtualKeyDown(uint32_t vk) noexcept {
    if (vk == 0) {
        return false;
    }
    return (GetAsyncKeyState(static_cast<int>(vk & 0xFFu)) & 0x8000) != 0;
}

void ProcessXInputGamepad(DWORD dwUserIndex, XINPUT_GAMEPAD& gamepad) {
    const ConfigData cfg = ConfigManager::Instance().GetSnapshot();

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

    GasInputFrame frame{};
    frame.rawRightTrigger = gamepad.bRightTrigger;
    frame.rawLeftTrigger = gamepad.bLeftTrigger;
    frame.primaryGasKeyDown = IsVirtualKeyDown(cfg.gasKeyVirtualCode);
    frame.secondaryGasKeyDown = IsVirtualKeyDown(cfg.secondaryGasKeyVirtualCode);
    frame.brakeKeyDown = IsVirtualKeyDown(cfg.brakeKeyVirtualCode);
    frame.menuOpen = g_menuOpen.load(std::memory_order_acquire);
    frame.killSwitchPressed = IsVirtualKeyDown(cfg.emergencyDisengageKey);

    const uint8_t computedGas = g_stateMachine.Update(frame, cfg);
    gamepad.bRightTrigger = computedGas;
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

}  // namespace

bool Initialize(LogCallback logger) {
    {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        g_logger = std::move(logger);
    }

    if (g_initialized.load(std::memory_order_acquire)) {
        return true;
    }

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

    if (hookedModules == 0) {
        LogMsg("ERROR", "Failed to locate or hook any XInput library.");
        if (g_minHookInitializedByUs) {
            MH_Uninitialize();
            g_minHookInitializedByUs = false;
        }
        return false;
    }

    g_initialized.store(true, std::memory_order_release);
    LogMsg("INFO", "Input hooking module initialized (" + std::to_string(hookedModules) +
                       " XInput module(s) hooked).");
    return true;
}

void Shutdown() {
    if (!g_initialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    g_stateMachine.EmergencyReset();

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

}  // namespace SmoothGas::InputHook
