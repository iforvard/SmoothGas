#pragma once

#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>

#include "gas_logic.h"

namespace SmoothGas::InputHook {

using LogCallback = std::function<void(const char* level, const std::string& message)>;

// Hooks GameInput gamepad readings when available and retains XInput as a
// fallback across XInput DLLs (1_4, 1_3, 9_1_0). No game memory offsets.
bool Initialize(LogCallback logger = nullptr);

// Disables and removes all installed XInput hooks.
void Shutdown();

bool IsInitialized() noexcept;

// Provides access to the shared throttle state machine instance.
GasLogicStateMachine& GetStateMachine() noexcept;

// Menu state flag (set by trainer menu in Step 4).
void SetMenuOpen(bool open) noexcept;
bool IsMenuOpen() noexcept;

// Window focus-loss failsafe (invoked on WM_KILLFOCUS / inactive WM_ACTIVATE).
void NotifyFocusLost() noexcept;

// Emergency register reset (cancels cruise and zeroes throttle).
void EmergencyReset() noexcept;

// ---------------------------------------------------------------------------
// Trainer-menu input isolation API
// ---------------------------------------------------------------------------

// Reads the REAL (unhooked) key state for the mod's own sampling (trainer menu
// navigation and bound-key checks) so isolation never blinds the mod itself.
// Uses the original function pointers saved by MH_CreateHook; falls back to
// the raw API when no hook is installed.
SHORT ReadRealGetAsyncKeyState(int vk) noexcept;
SHORT ReadRealGetKeyState(int vk) noexcept;

// Reads the REAL (unhooked) XInputGetState for the mod's own gamepad sampling
// (trainer menu navigation) so gamepad isolation never blinds the menu itself.
// Uses the original function pointers saved by MH_CreateHook; falls back to
// dynamic resolution when no XInput hook is installed.
DWORD ReadRealXInputGetState(DWORD dwUserIndex, XINPUT_STATE* pState) noexcept;

// Marks the calling thread as a trusted key-state consumer for the duration of
// the scope, so the GetAsyncKeyState/GetKeyState isolation hooks deliver real
// key state to internal ImGui sampling (e.g. ImGui_ImplWin32's IsVkDown
// workarounds) instead of the neutralized state delivered to the game.
void BeginTrustedKeyState() noexcept;
void EndTrustedKeyState() noexcept;

// RAII helper that marks the calling thread as a trusted key-state consumer
// for the lifetime of the scope (equivalent to Begin/EndTrustedKeyState).
class TrustedKeyStateScope {
public:
    TrustedKeyStateScope() noexcept { BeginTrustedKeyState(); }
    ~TrustedKeyStateScope() noexcept { EndTrustedKeyState(); }
};

}  // namespace SmoothGas::InputHook
