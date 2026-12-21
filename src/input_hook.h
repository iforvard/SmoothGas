#pragma once

#include <functional>
#include <string>

#include "gas_logic.h"
#include "vehicle_control_gate.h"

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

VehicleControlSnapshot GetVehicleControlSnapshot() noexcept;
VehicleControlState GetVehicleControlState() noexcept;
bool IsVehicleControlSnapshotCurrent(const VehicleControlSnapshot& snapshot) noexcept;
VehicleControlTransition PublishVehicleControlState(VehicleControlState state);

}  // namespace SmoothGas::InputHook
