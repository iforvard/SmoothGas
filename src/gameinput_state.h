#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace SmoothGas {

struct GameInputGamepadStateAbi {
    uint32_t buttons;
    float leftTrigger;
    float rightTrigger;
    float leftThumbstickX;
    float leftThumbstickY;
    float rightThumbstickX;
    float rightThumbstickY;
};

static_assert(sizeof(GameInputGamepadStateAbi) == 28);
static_assert(offsetof(GameInputGamepadStateAbi, rightTrigger) == 8);

inline uint8_t GameInputTriggerToByte(float trigger) noexcept {
    if (!std::isfinite(trigger)) {
        return 0;
    }
    return static_cast<uint8_t>(std::lround(std::clamp(trigger, 0.0f, 1.0f) * 255.0f));
}

inline void ApplyGasToGameInputState(GameInputGamepadStateAbi& state, uint8_t gas) noexcept {
    state.rightTrigger = static_cast<float>(gas) / 255.0f;
}

}  // namespace SmoothGas
