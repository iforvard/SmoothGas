#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

#include "config.h"

namespace SmoothGas {

enum class CruiseState : int {
    None = 0,
    HoldLock = 1,      // STATE_HOLD_LOCK: Double-Tap current throttle lock
    TriplePreset = 2   // STATE_TRIPLE_PRESET: Triple-Tap preset throttle lock
};

struct GasInputFrame {
    uint8_t rawRightTrigger = 0;    // Gamepad RT (0..255)
    uint8_t rawLeftTrigger = 0;     // Gamepad LT (0..255)
    bool primaryGasKeyDown = false;
    bool secondaryGasKeyDown = false;
    bool brakeKeyDown = false;
    bool menuOpen = false;
    bool killSwitchPressed = false;
};

struct GasTelemetry {
    float internalGas = 0.0f;
    uint8_t outputGas = 0;
    CruiseState cruiseState = CruiseState::None;
    int activePresetIndex = -1;     // 0-based index when in TriplePreset
    uint8_t activePresetValue = 0;  // Target preset level (0..255)
    bool isCoasting = false;
    bool isThrottleActive = false;
    bool isBrakeActive = false;
};

// Thread-safe analog throttle state machine.
// Zero memory offsets: consumes OS-level trigger and virtual-key states only.
class GasLogicStateMachine {
public:
    static constexpr float kMaxDeltaTimeSeconds = 0.05f;  // 50 ms clamp

    GasLogicStateMachine() = default;

    GasLogicStateMachine(const GasLogicStateMachine&) = delete;
    GasLogicStateMachine& operator=(const GasLogicStateMachine&) = delete;

    // Real-time update using steady_clock delta time (clamped to <= 50 ms).
    uint8_t Update(const GasInputFrame& input, const ConfigData& cfg);

    // Deterministic update with explicit delta time (seconds).
    // Intended for tests and callers that manage their own monotonic clock.
    uint8_t Update(const GasInputFrame& input, const ConfigData& cfg, float dtSeconds);

    // Full deterministic update with explicit delta time and monotonic timestamp (ms).
    uint8_t UpdateAt(const GasInputFrame& input, const ConfigData& cfg, float dtSeconds, int64_t nowMs);

    // Immediately cancels all cruise states, zeroes throttle registers, and clears tap history.
    void EmergencyReset() noexcept;

    // Alias for EmergencyReset invoked on WM_KILLFOCUS / inactive WM_ACTIVATE.
    void OnFocusLost() noexcept;

    // Lock-free telemetry snapshot for HUD overlays and diagnostics.
    GasTelemetry GetTelemetry() const noexcept;

    // Individual lock-free getters for hot paths.
    uint8_t GetOutputGas() const noexcept;
    float GetInternalGas() const noexcept;
    CruiseState GetCruiseState() const noexcept;

private:
    void ResetInternalLocked() noexcept;
    void PublishTelemetryLocked(bool throttleActive, bool brakeActive) noexcept;

    mutable std::mutex stateMutex_;

    // Internal state-machine registers (guarded by stateMutex_).
    float internalGas_ = 0.0f;
    uint8_t outputGas_ = 0;
    float lockedGas_ = 0.0f;
    CruiseState cruiseState_ = CruiseState::None;
    int activePresetIndex_ = -1;
    int lastPresetIndex_ = -1;
    uint8_t activePresetValue_ = 0;
    bool isCoasting_ = false;

    bool prevGasActive_ = false;
    int tapCount_ = 0;
    int64_t lastTapMs_ = 0;
    int64_t holdLockEnteredMs_ = 0;

    bool hasLastTick_ = false;
    std::chrono::steady_clock::time_point lastTick_{};
    int64_t clockOriginMs_ = 0;
    bool hasClockOrigin_ = false;
    int64_t simTimeMs_ = 0;

    // Lock-free atomic mirrors shared with render/UI threads.
    std::atomic<float> atomicInternalGas_{0.0f};
    std::atomic<uint8_t> atomicOutputGas_{0};
    std::atomic<int> atomicCruiseState_{static_cast<int>(CruiseState::None)};
    std::atomic<int> atomicActivePresetIndex_{-1};
    std::atomic<uint8_t> atomicActivePresetValue_{0};
    std::atomic<bool> atomicIsCoasting_{false};
    std::atomic<bool> atomicIsThrottleActive_{false};
    std::atomic<bool> atomicIsBrakeActive_{false};
};

}  // namespace SmoothGas
