#include "gas_logic.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace SmoothGas {
namespace {

bool EvaluateThrottleSignal(const GasInputFrame& input, const ConfigData& cfg) noexcept {
    const bool rtActive = static_cast<int>(input.rawRightTrigger) > cfg.triggerThreshold;
    const bool keyActive = input.primaryGasKeyDown || input.secondaryGasKeyDown;

    switch (cfg.inputSource) {
        case InputSource::GamepadOnly:
            return rtActive;
        case InputSource::KeyboardOnly:
            return keyActive;
        case InputSource::Hybrid:
        default:
            return rtActive || keyActive;
    }
}

bool EvaluateBrakeSignal(const GasInputFrame& input, const ConfigData& cfg) noexcept {
    const bool ltActive = static_cast<int>(input.rawLeftTrigger) > cfg.triggerThreshold;
    return ltActive || input.brakeKeyDown;
}

uint8_t ClampGasByte(float value) noexcept {
    if (!std::isfinite(value)) {
        return 0;
    }
    return static_cast<uint8_t>(std::clamp(value, 0.0f, 255.0f));
}

}  // namespace

uint8_t GasLogicStateMachine::Update(const GasInputFrame& input, const ConfigData& cfg) {
    const auto now = std::chrono::steady_clock::now();
    const int64_t nowSteadyMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();

    float dtSeconds = 0.0f;
    int64_t relativeNowMs = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (!hasClockOrigin_) {
            clockOriginMs_ = nowSteadyMs;
            hasClockOrigin_ = true;
        }
        relativeNowMs = nowSteadyMs - clockOriginMs_;

        if (hasLastTick_) {
            dtSeconds = std::chrono::duration<float>(now - lastTick_).count();
        }
        lastTick_ = now;
        hasLastTick_ = true;
    }

    return UpdateAt(input, cfg, dtSeconds, relativeNowMs);
}

uint8_t GasLogicStateMachine::Update(const GasInputFrame& input, const ConfigData& cfg, float dtSeconds) {
    const float safeDt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f) ? dtSeconds : 0.0f;
    int64_t nextSimMs = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        simTimeMs_ += static_cast<int64_t>(std::llround(safeDt * 1000.0f));
        nextSimMs = simTimeMs_;
    }
    return UpdateAt(input, cfg, safeDt, nextSimMs);
}

uint8_t GasLogicStateMachine::UpdateAt(
    const GasInputFrame& input,
    const ConfigData& cfg,
    float dtSeconds,
    int64_t nowMs
) {
    std::lock_guard<std::mutex> lock(stateMutex_);

    // Hidden mode (InterceptControl disabled): the state machine stays fully
    // inert. Tap gestures, cruise locks, and presets must never engage, and
    // the raw trigger value passes through untouched.
    if (!cfg.interceptControl) {
        ResetInternalLocked();
        PublishTelemetryLocked(false, false);
        return input.rawRightTrigger;
    }

    // Clamp delta_t to prevent erratic acceleration on frame spikes or pauses.
    const float dt = std::isfinite(dtSeconds)
        ? std::clamp(dtSeconds, 0.0f, kMaxDeltaTimeSeconds)
        : 0.0f;

    const float maxGasFloat = static_cast<float>(std::clamp(cfg.maxGas, 1, 255));
    const bool gasActive = !input.menuOpen && EvaluateThrottleSignal(input, cfg);
    const bool brakeActive = EvaluateBrakeSignal(input, cfg);

    // Emergency kill-switch immediately resets everything.
    if (input.killSwitchPressed) {
        ResetInternalLocked();
        PublishTelemetryLocked(false, brakeActive);
        return 0;
    }

    // While the in-game trainer menu is open, do not leak throttle output to the vehicle.
    if (input.menuOpen) {
        prevGasActive_ = false;
        isCoasting_ = false;
        outputGas_ = 0;
        if (brakeActive) {
            ResetInternalLocked();
        }
        PublishTelemetryLocked(false, brakeActive);
        return 0;
    }

    // Top-Priority Brake Rule: pressing brake ALWAYS cancels both cruise modes
    // and unconditionally zeroes internal_gas and output_gas.
    // (Takes precedence over CancelOnBrake per specification Section 3.2.)
    if (brakeActive) {
        ResetInternalLocked();
        PublishTelemetryLocked(gasActive, true);
        return 0;
    }

    // Bypass mode: direct 1:1 raw driver input passthrough with no filtering.
    if (cfg.mode == OperationMode::Bypass) {
        cruiseState_ = CruiseState::None;
        activePresetIndex_ = -1;
        activePresetValue_ = 0;
        isCoasting_ = false;
        tapCount_ = 0;
        prevGasActive_ = gasActive;
        outputGas_ = input.rawRightTrigger;
        internalGas_ = static_cast<float>(outputGas_);
        PublishTelemetryLocked(gasActive, false);
        return outputGas_;
    }

    // Expire stale tap windows so delayed presses never collide with gestures.
    if (cruiseState_ == CruiseState::None && tapCount_ > 0) {
        const int64_t elapsed = nowMs - lastTapMs_;
        if ((tapCount_ == 1 && elapsed > cfg.doubleTapWindowMs) ||
            (tapCount_ == 2 && elapsed > cfg.tripleTapWindowMs)) {
            tapCount_ = 0;
        }
    } else if (cruiseState_ == CruiseState::HoldLock && tapCount_ == 2) {
        if ((nowMs - holdLockEnteredMs_) > cfg.debounceConfirmationMs) {
            // Double-tap lock is confirmed; subsequent tap cancels cruise cleanly.
            tapCount_ = 0;
        }
    }

    const bool gasJustPressed = gasActive && !prevGasActive_;
    prevGasActive_ = gasActive;

    const auto engagePresetCruise = [&]() {
        const std::vector<uint8_t>& levels = cfg.presetLevels;
        const int count = static_cast<int>(levels.size());
        uint8_t presetVal = 255;
        if (count > 0) {
            if (cfg.tripleTapBehavior == TripleTapBehavior::CyclePresets) {
                activePresetIndex_ = (lastPresetIndex_ + 1) % count;
            } else {
                activePresetIndex_ = 0;
            }
            lastPresetIndex_ = activePresetIndex_;
            presetVal = static_cast<uint8_t>(std::clamp<int>(levels[activePresetIndex_], 1, cfg.maxGas));
        } else {
            activePresetIndex_ = 0;
            lastPresetIndex_ = 0;
            presetVal = static_cast<uint8_t>(std::clamp(64, 1, cfg.maxGas));
        }

        cruiseState_ = CruiseState::TriplePreset;
        activePresetValue_ = presetVal;
        lockedGas_ = static_cast<float>(presetVal);
        internalGas_ = lockedGas_;
        outputGas_ = presetVal;
        isCoasting_ = false;
        tapCount_ = 0;
    };

    if (gasJustPressed) {
        if (cruiseState_ == CruiseState::HoldLock) {
            // Seamless upgrade from Double-Tap HoldLock to Triple-Tap Preset Cruise.
            if (cfg.tripleTapEnabled && tapCount_ == 2 &&
                (nowMs - holdLockEnteredMs_) <= cfg.debounceConfirmationMs) {
                engagePresetCruise();
            } else {
                // Single throttle tap cancels HoldLock immediately.
                cruiseState_ = CruiseState::None;
                activePresetIndex_ = -1;
                activePresetValue_ = 0;
                tapCount_ = 1;
                lastTapMs_ = nowMs;
            }
        } else if (cruiseState_ == CruiseState::TriplePreset) {
            // Single tap disengages Preset Cruise; if followed by two rapid taps,
            // it seamlessly advances to the next preset slot.
            cruiseState_ = CruiseState::None;
            activePresetIndex_ = -1;
            activePresetValue_ = 0;
            tapCount_ = 1;
            lastTapMs_ = nowMs;
        } else {
            // CruiseState::None
            const int64_t elapsed = nowMs - lastTapMs_;
            if (tapCount_ == 1 && elapsed <= cfg.doubleTapWindowMs) {
                lastTapMs_ = nowMs;
                if (cfg.doubleTapEnabled) {
                    // Instant Double-Tap lock with zero latency.
                    cruiseState_ = CruiseState::HoldLock;
                    activePresetIndex_ = -1;
                    activePresetValue_ = 0;
                    lockedGas_ = std::clamp(internalGas_, 0.0f, maxGasFloat);
                    internalGas_ = lockedGas_;
                    outputGas_ = ClampGasByte(lockedGas_);
                    isCoasting_ = false;
                    holdLockEnteredMs_ = nowMs;
                    tapCount_ = 2;
                } else if (cfg.tripleTapEnabled) {
                    // Allow triple-tap gesture tracking even when double-tap lock is disabled.
                    tapCount_ = 2;
                } else {
                    tapCount_ = 1;
                }
            } else if (tapCount_ == 2 && cfg.tripleTapEnabled && elapsed <= cfg.tripleTapWindowMs) {
                engagePresetCruise();
            } else {
                tapCount_ = 1;
                lastTapMs_ = nowMs;
            }
        }
    }

    // Apply output computation for the active cruise or manual mode.
    if (cruiseState_ == CruiseState::HoldLock) {
        lockedGas_ = std::clamp(lockedGas_, 0.0f, maxGasFloat);
        internalGas_ = lockedGas_;
        outputGas_ = ClampGasByte(lockedGas_);
        isCoasting_ = false;
    } else if (cruiseState_ == CruiseState::TriplePreset) {
        const uint8_t clampedPreset = static_cast<uint8_t>(std::clamp<int>(activePresetValue_, 0, cfg.maxGas));
        activePresetValue_ = clampedPreset;
        internalGas_ = static_cast<float>(clampedPreset);
        outputGas_ = clampedPreset;
        isCoasting_ = false;
    } else if (cfg.mode == OperationMode::CoastAndCatchUp) {
        if (gasActive) {
            internalGas_ = std::min(internalGas_ + (cfg.rampUpSpeed * dt), maxGasFloat);
            outputGas_ = ClampGasByte(internalGas_);
            isCoasting_ = false;
        } else {
            internalGas_ = std::max(internalGas_ - (cfg.coastFallSpeed * dt), 0.0f);
            outputGas_ = ClampGasByte(internalGas_);
            isCoasting_ = (internalGas_ > 0.0f);
        }
    } else {
        // OperationMode::LinearSmooth
        if (gasActive) {
            internalGas_ = std::min(internalGas_ + (cfg.rampUpSpeed * dt), maxGasFloat);
        } else {
            internalGas_ = std::max(internalGas_ - (cfg.releaseDropSpeed * dt), 0.0f);
        }
        outputGas_ = ClampGasByte(internalGas_);
        isCoasting_ = false;
    }

    PublishTelemetryLocked(gasActive, false);
    return outputGas_;
}

void GasLogicStateMachine::EmergencyReset() noexcept {
    std::lock_guard<std::mutex> lock(stateMutex_);
    ResetInternalLocked();
    PublishTelemetryLocked(false, false);
}

void GasLogicStateMachine::OnFocusLost() noexcept {
    EmergencyReset();
}

void GasLogicStateMachine::ResetInternalLocked() noexcept {
    internalGas_ = 0.0f;
    outputGas_ = 0;
    lockedGas_ = 0.0f;
    cruiseState_ = CruiseState::None;
    activePresetIndex_ = -1;
    activePresetValue_ = 0;
    isCoasting_ = false;
    prevGasActive_ = false;
    tapCount_ = 0;
    lastTapMs_ = 0;
    holdLockEnteredMs_ = 0;
}

void GasLogicStateMachine::PublishTelemetryLocked(bool throttleActive, bool brakeActive) noexcept {
    atomicInternalGas_.store(internalGas_, std::memory_order_release);
    atomicOutputGas_.store(outputGas_, std::memory_order_release);
    atomicCruiseState_.store(static_cast<int>(cruiseState_), std::memory_order_release);
    atomicActivePresetIndex_.store(activePresetIndex_, std::memory_order_release);
    atomicActivePresetValue_.store(activePresetValue_, std::memory_order_release);
    atomicIsCoasting_.store(isCoasting_, std::memory_order_release);
    atomicIsThrottleActive_.store(throttleActive, std::memory_order_release);
    atomicIsBrakeActive_.store(brakeActive, std::memory_order_release);
}

GasTelemetry GasLogicStateMachine::GetTelemetry() const noexcept {
    GasTelemetry t{};
    t.internalGas = atomicInternalGas_.load(std::memory_order_acquire);
    t.outputGas = atomicOutputGas_.load(std::memory_order_acquire);
    t.cruiseState = static_cast<CruiseState>(atomicCruiseState_.load(std::memory_order_acquire));
    t.activePresetIndex = atomicActivePresetIndex_.load(std::memory_order_acquire);
    t.activePresetValue = atomicActivePresetValue_.load(std::memory_order_acquire);
    t.isCoasting = atomicIsCoasting_.load(std::memory_order_acquire);
    t.isThrottleActive = atomicIsThrottleActive_.load(std::memory_order_acquire);
    t.isBrakeActive = atomicIsBrakeActive_.load(std::memory_order_acquire);
    return t;
}

uint8_t GasLogicStateMachine::GetOutputGas() const noexcept {
    return atomicOutputGas_.load(std::memory_order_acquire);
}

float GasLogicStateMachine::GetInternalGas() const noexcept {
    return atomicInternalGas_.load(std::memory_order_acquire);
}

CruiseState GasLogicStateMachine::GetCruiseState() const noexcept {
    return static_cast<CruiseState>(atomicCruiseState_.load(std::memory_order_acquire));
}

}  // namespace SmoothGas
