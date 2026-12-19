#pragma once

#include <functional>
#include <string>

#include "gas_logic.h"

namespace SmoothGas::InputHook {

using LogCallback = std::function<void(const char* level, const std::string& message)>;

// Initializes MinHook and installs trampoline hooks for XInputGetState and
// XInputGetStateEx across available XInput DLLs (1_4, 1_3, 9_1_0).
// Zero memory offsets: strictly intercepts documented/ordinal WinAPI exports.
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

}  // namespace SmoothGas::InputHook
