#include "gameinput_state.h"
#include "gas_logic.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

SmoothGas::GasInputFrame Frame(uint8_t rightTrigger, bool gasKey = false) {
    SmoothGas::GasInputFrame frame{};
    frame.rawRightTrigger = rightTrigger;
    frame.primaryGasKeyDown = gasKey;
    return frame;
}

void TestRawGameInputToSmoothedState() {
    using namespace SmoothGas;

    ConfigData cfg{};
    cfg.inputSource = InputSource::Hybrid;
    cfg.mode = OperationMode::CoastAndCatchUp;

    GameInputGamepadStateAbi state{
        0x1234u, 0.2f, 1.0f, -0.5f, 0.75f, 0.25f, -1.0f
    };
    GasLogicStateMachine machine;
    const uint8_t rawGas = GameInputTriggerToByte(state.rightTrigger);
    const uint8_t output = machine.UpdateAt(Frame(rawGas), cfg, 0.05f, 50);
    ApplyGasToGameInputState(state, output);

    Require(rawGas == 255, "full GameInput trigger maps to the 0..255 input range");
    Require(output == 13, "raw trigger is smoothed by the existing state machine");
    Require(std::abs(state.rightTrigger - (13.0f / 255.0f)) < 0.00001f,
            "smoothed byte is returned as a normalized GameInput trigger");
    Require(state.buttons == 0x1234u && state.leftTrigger == 0.2f &&
                state.leftThumbstickX == -0.5f && state.leftThumbstickY == 0.75f &&
                state.rightThumbstickX == 0.25f && state.rightThumbstickY == -1.0f,
            "only the right trigger is changed");

    state.rightTrigger = 0.0f;
    const uint8_t released = machine.UpdateAt(
        Frame(GameInputTriggerToByte(state.rightTrigger)), cfg, 0.05f, 100);
    ApplyGasToGameInputState(state, released);
    Require(released == 7 && std::abs(state.rightTrigger - (7.0f / 255.0f)) < 0.00001f,
            "CoastAndCatchUp reaches zero only after its internal coast decay");
}

void TestCoastReleaseAndRampSpeed() {
    using namespace SmoothGas;

    ConfigData cfg{};
    cfg.inputSource = InputSource::Hybrid;
    cfg.mode = OperationMode::CoastAndCatchUp;
    cfg.rampUpSpeed = 260.0f;
    cfg.coastFallSpeed = 110.0f;
    cfg.presetLevels = {64, 128};

    GasLogicStateMachine machine;
    uint8_t output = 0;
    for (int i = 0; i < 20; ++i) {
        output = machine.UpdateAt(Frame(255), cfg, 0.05f, i * 50);
    }
    Require(output == 255, "0-to-255 ramp reaches full output after one second");

    output = machine.UpdateAt(Frame(0), cfg, 0.05f, 1000);
    Require(output == 249 && std::abs(machine.GetInternalGas() - 249.5f) < 0.001f,
            "Coast release immediately returns the decaying output instead of a hard zero");

    const float before = machine.GetInternalGas();
    (void)machine.UpdateAt(Frame(0), cfg, 0.05f, 1050);
    Require(machine.GetInternalGas() < before,
            "Coast internal register continues to decay while released");

    ConfigData featherCfg = cfg;
    featherCfg.doubleTapEnabled = false;
    featherCfg.tripleTapEnabled = false;
    GasLogicStateMachine featherMachine;
    for (int i = 0; i < 10; ++i) {
        output = featherMachine.UpdateAt(Frame(255), featherCfg, 0.05f, i * 50);
    }
    Require(output == 130, "feathering test reaches about 50% throttle");

    for (int i = 0; i < 4; ++i) {
        output = featherMachine.UpdateAt(Frame(0), featherCfg, 0.05f, 500 + i * 50);
    }
    Require(output == 108, "releasing briefly coasts smoothly to about 40%");

    output = featherMachine.UpdateAt(Frame(255), featherCfg, 0.05f, 700);
    output = featherMachine.UpdateAt(Frame(255), featherCfg, 0.05f, 750);
    Require(output == 134 && featherMachine.GetCruiseState() == CruiseState::None,
            "reapplying gas smoothly returns toward 50% without engaging cruise");
}

void TestRepeatedHeldKeyboardSamplesAdvanceSmoothly() {
    using namespace SmoothGas;

    ConfigData cfg{};
    cfg.inputSource = InputSource::Hybrid;
    cfg.mode = OperationMode::CoastAndCatchUp;
    GasLogicStateMachine machine;
    uint8_t previousOutput = 0;
    uint8_t output = 0;

    for (int frame = 1; frame <= 60; ++frame) {
        output = machine.UpdateAt(
            Frame(0, true),
            cfg,
            1.0f / 60.0f,
            static_cast<int64_t>(frame) * 1000 / 60);
        Require(output >= previousOutput,
                "unchanged held-key samples produce a monotonic throttle ramp");
        Require(machine.GetTelemetry().outputGas == output,
                "UI telemetry stays equal to the latest throttle sent to the game");
        previousOutput = output;
    }

    Require(output == 255,
            "repeated held-key samples advance to full throttle without requiring other keys");

    const uint8_t released = machine.UpdateAt(
        Frame(0, false), cfg, 1.0f / 60.0f, 1017);
    Require(released < output && released > 0,
            "release produces a visible, nonzero decaying output");
}

void TestHybridKeyboardAndCruisePresetOutput() {
    using namespace SmoothGas;

    ConfigData cfg{};
    cfg.inputSource = InputSource::Hybrid;
    cfg.mode = OperationMode::CoastAndCatchUp;
    cfg.presetLevels = {64, 128};
    GasLogicStateMachine machine;
    GameInputGamepadStateAbi state{};

    const auto apply = [&](uint8_t rawTrigger, bool keyDown, float dt, int64_t now) {
        const uint8_t output = machine.UpdateAt(Frame(rawTrigger, keyDown), cfg, dt, now);
        ApplyGasToGameInputState(state, output);
        return output;
    };

    Require(apply(0, true, 0.05f, 0) == 13,
            "Hybrid input treats the configured keyboard throttle as gas");
    (void)apply(0, false, 0.05f, 50);
    const uint8_t locked = apply(0, true, 0.05f, 100);
    Require(machine.GetCruiseState() == CruiseState::HoldLock && locked > 0,
            "double-tap locks the current throttle output");
    (void)apply(0, false, 0.01f, 125);
    const uint8_t preset = apply(0, true, 0.01f, 150);
    Require(machine.GetCruiseState() == CruiseState::TriplePreset && preset == 64,
            "third tap selects and passes the configured first preset");
    Require(std::abs(state.rightTrigger - (64.0f / 255.0f)) < 0.00001f,
            "preset output reaches the GameInput state");
}

void TestCruiseLocksThenPresetReplacesCurrentOutput() {
    using namespace SmoothGas;

    ConfigData cfg{};
    cfg.inputSource = InputSource::Hybrid;
    cfg.mode = OperationMode::CoastAndCatchUp;
    cfg.rampUpSpeed = 260.0f;
    cfg.presetLevels = {64, 128};
    cfg.doubleTapEnabled = true;
    cfg.tripleTapEnabled = true;

    GasLogicStateMachine machine;
    uint8_t output = 0;
    for (int i = 0; i < 20; ++i) {
        output = machine.UpdateAt(Frame(255, true), cfg, 0.05f, i * 50);
    }
    Require(output == 255, "manual output reaches a stable level before double-tap");

    output = machine.UpdateAt(Frame(0, false), cfg, 0.05f, 1000);
    output = machine.UpdateAt(Frame(0, true), cfg, 0.05f, 1050);
    output = machine.UpdateAt(Frame(0, false), cfg, 0.05f, 1100);
    output = machine.UpdateAt(Frame(0, true), cfg, 0.05f, 1150);

    Require(machine.GetCruiseState() == CruiseState::HoldLock,
            "double-tap engages hold lock");
    Require(output == 249,
            "double-tap locks the current throttle instead of a different preset level");

    (void)machine.UpdateAt(Frame(0, false), cfg, 0.05f, 1200);
    output = machine.UpdateAt(Frame(0, true), cfg, 0.05f, 1250);
    Require(machine.GetCruiseState() == CruiseState::TriplePreset,
            "triple-tap replaces hold lock with a preset");
    Require(output == 64,
            "triple-tap passes the selected preset instead of retaining the old held level");
}

void TestGameInputTriggerConversionBounds() {
    using namespace SmoothGas;

    Require(GameInputTriggerToByte(0.5f) == 128, "normalized trigger conversion rounds to nearest byte");
    Require(GameInputTriggerToByte(-1.0f) == 0, "negative trigger values clamp to zero");
    Require(GameInputTriggerToByte(2.0f) == 255, "trigger values above one clamp to 255");
    Require(GameInputTriggerToByte(std::numeric_limits<float>::quiet_NaN()) == 0,
            "non-finite trigger values safely map to zero");
}

}  // namespace

int main() {
    TestRawGameInputToSmoothedState();
    TestCoastReleaseAndRampSpeed();
    TestRepeatedHeldKeyboardSamplesAdvanceSmoothly();
    TestHybridKeyboardAndCruisePresetOutput();
    TestCruiseLocksThenPresetReplacesCurrentOutput();
    TestGameInputTriggerConversionBounds();
    std::cout << "Gas input tests passed.\n";
    return EXIT_SUCCESS;
}
