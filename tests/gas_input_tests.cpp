#include "gameinput_state.h"
#include "gas_logic.h"
#include "vehicle_control_gate.h"

#include <cmath>
#include <cstring>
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
    for (int i = 0; i < 10; ++i) {
        output = machine.UpdateAt(Frame(255, true), cfg, 0.05f, i * 50);
    }
    Require(output == 130, "manual output reaches about 50% before double-tap");

    output = machine.UpdateAt(Frame(0, false), cfg, 0.05f, 500);
    output = machine.UpdateAt(Frame(0, true), cfg, 0.05f, 550);
    output = machine.UpdateAt(Frame(0, false), cfg, 0.05f, 600);
    output = machine.UpdateAt(Frame(0, true), cfg, 0.05f, 650);

    Require(machine.GetCruiseState() == CruiseState::HoldLock,
            "double-tap engages hold lock");
    Require(output == 132,
            "double-tap locks the current throttle near 50%");

    (void)machine.UpdateAt(Frame(0, false), cfg, 0.05f, 700);
    output = machine.UpdateAt(Frame(0, true), cfg, 0.05f, 750);
    Require(machine.GetCruiseState() == CruiseState::TriplePreset,
            "triple-tap replaces hold lock with a preset");
    Require(output == 64,
            "triple-tap changes an existing 50% lock to the selected 25% preset");
}

void TestGameInputTriggerConversionBounds() {
    using namespace SmoothGas;

    Require(GameInputTriggerToByte(0.5f) == 128, "normalized trigger conversion rounds to nearest byte");
    Require(GameInputTriggerToByte(-1.0f) == 0, "negative trigger values clamp to zero");
    Require(GameInputTriggerToByte(2.0f) == 255, "trigger values above one clamp to 255");
    Require(GameInputTriggerToByte(std::numeric_limits<float>::quiet_NaN()) == 0,
            "non-finite trigger values safely map to zero");
}

SmoothGas::VehicleQueryResult MakeVehicleQuery(
    bool isInVehicle,
    uint64_t playerLow,
    uint64_t vehicleLow,
    uint64_t driverLow
) {
    SmoothGas::VehicleQueryResult query{};
    query.apiAvailable = true;
    query.playerPedAvailable = true;
    query.inVehicleQueryAvailable = true;
    query.vehicleQueryAvailable = true;
    query.driverSeatQueryAvailable = isInVehicle;
    query.isInVehicle = isInVehicle;
    query.playerPedLow = playerLow;
    query.vehicleLow = vehicleLow;
    query.driverPedLow = driverLow;
    return query;
}

void TestVehicleQueryStateResolution() {
    using namespace SmoothGas;

    VehicleQueryResult query = MakeVehicleQuery(false, 10, 0, 0);
    Require(ResolveVehicleControlState(query) == VehicleControlState::NotDriver,
            "on-foot native results resolve to NotDriver");

    query = MakeVehicleQuery(true, 10, 20, 10);
    Require(ResolveVehicleControlState(query) == VehicleControlState::Driver,
            "only the ped occupying the driver seat resolves to Driver");

    query.driverPedLow = 30;
    Require(ResolveVehicleControlState(query) == VehicleControlState::NotDriver,
            "a passenger resolves to NotDriver");

    query.apiAvailable = false;
    Require(ResolveVehicleControlState(query) == VehicleControlState::Unknown,
            "missing native API resolves to Unknown");

    query = MakeVehicleQuery(false, 0, 0, 0);
    Require(ResolveVehicleControlState(query) == VehicleControlState::Unknown,
            "missing player ped/query results resolve to Unknown");

    query = MakeVehicleQuery(false, 10, 20, 0);
    Require(ResolveVehicleControlState(query) == VehicleControlState::Unknown,
            "inconsistent on-foot and vehicle query results resolve to Unknown");

    query = MakeVehicleQuery(true, 10, 20, 0);
    query.driverSeatQueryAvailable = false;
    Require(ResolveVehicleControlState(query) == VehicleControlState::Unknown,
            "failed driver-seat query resolves to Unknown");
}

void TestVehicleGatePassesNonDriverSamplesThroughExactly() {
    using namespace SmoothGas;

    struct XInputSample {
        uint16_t buttons;
        uint8_t leftTrigger;
        uint8_t rightTrigger;
        int16_t leftX;
        int16_t leftY;
        int16_t rightX;
        int16_t rightY;
    };

    const VehicleControlState nonDriverStates[] = {
        VehicleControlState::NotDriver,
        VehicleControlState::Unknown,
    };
    for (const VehicleControlState controlState : nonDriverStates) {
        GameInputGamepadStateAbi gameInput{
            0xA55Au, 0.1234567f, 0.456789f, -0.5f, 0.75f, 0.25f, -1.0f
        };
        const GameInputGamepadStateAbi originalGameInput = gameInput;
        const VehicleControlSnapshot snapshot{controlState, 4};
        const bool gameInputProcessed = VehicleControlGate::ApplyOnlyWhenDriver(
            snapshot,
            gameInput,
            [](GameInputGamepadStateAbi& sample) {
                sample.rightTrigger = 0.0f;
                sample.buttons = 0;
            },
            [](const VehicleControlSnapshot&) { return true; });
        Require(!gameInputProcessed &&
                    std::memcmp(&gameInput, &originalGameInput, sizeof(gameInput)) == 0,
                "non-driver GameInput state, including unrelated fields, is byte-for-byte unchanged");

        XInputSample xinput{0x5AA5u, 32, 241, -1234, 5678, -9012, 3456};
        const XInputSample originalXinput = xinput;
        const bool xinputProcessed = VehicleControlGate::ApplyOnlyWhenDriver(
            snapshot,
            xinput,
            [](XInputSample& sample) {
                sample.rightTrigger = 0;
                sample.buttons = 0;
            },
            [](const VehicleControlSnapshot&) { return true; });
        Require(!xinputProcessed &&
                    std::memcmp(&xinput, &originalXinput, sizeof(xinput)) == 0,
                "non-driver XInput readings are byte-for-byte unchanged");
    }
}

void TestDriverGatePreservesExistingSmoothingAndRollsBackRapidExit() {
    using namespace SmoothGas;

    VehicleControlGate gate;
    GasLogicStateMachine machine;
    ConfigData cfg{};
    cfg.inputSource = InputSource::GamepadOnly;
    cfg.mode = OperationMode::CoastAndCatchUp;
    cfg.rampUpSpeed = 260.0f;

    (void)gate.Publish(VehicleControlState::Driver, 100, [] {});
    GameInputGamepadStateAbi state{};
    state.rightTrigger = 1.0f;
    const VehicleControlSnapshot snapshot = gate.Read(100);
    const bool processed = VehicleControlGate::ApplyOnlyWhenDriver(
        snapshot,
        state,
        [&](GameInputGamepadStateAbi& sample) {
            const uint8_t output = machine.UpdateAt(
                Frame(GameInputTriggerToByte(sample.rightTrigger)), cfg, 0.05f, 50);
            ApplyGasToGameInputState(sample, output);
        },
        [&](const VehicleControlSnapshot& prior) {
            const VehicleControlSnapshot current = gate.Read(101);
            return current.state == VehicleControlState::Driver &&
                   current.generation == prior.generation;
        });
    Require(processed && std::abs(state.rightTrigger - (13.0f / 255.0f)) < 0.00001f,
            "confirmed driver control retains the existing throttle smoothing output");

    GameInputGamepadStateAbi rapidExit{
        0x3210u, 0.25f, 0.33333334f, -0.25f, 0.5f, -0.75f, 1.0f
    };
    const GameInputGamepadStateAbi original = rapidExit;
    const VehicleControlSnapshot beforeExit = gate.Read(101);
    const bool leaked = VehicleControlGate::ApplyOnlyWhenDriver(
        beforeExit,
        rapidExit,
        [&](GameInputGamepadStateAbi& sample) {
            const uint8_t output = machine.UpdateAt(
                Frame(GameInputTriggerToByte(sample.rightTrigger)), cfg, 0.05f, 100);
            ApplyGasToGameInputState(sample, output);
            (void)gate.Publish(VehicleControlState::NotDriver, 102, [&] {
                machine.EmergencyReset();
            });
        },
        [&](const VehicleControlSnapshot& prior) {
            const VehicleControlSnapshot current = gate.Read(102);
            return current.state == VehicleControlState::Driver &&
                   current.generation == prior.generation;
        });
    Require(!leaked && std::memcmp(&rapidExit, &original, sizeof(rapidExit)) == 0,
            "a rapid driver-to-on-foot transition restores the entire raw GameInput sample");
    Require(machine.GetOutputGas() == 0 && machine.GetCruiseState() == CruiseState::None,
            "the transition resets throttle state before a processed sample can escape");
}

void ApplyTripleTap(
    SmoothGas::GasLogicStateMachine& machine,
    const SmoothGas::ConfigData& cfg,
    int64_t startMs
) {
    using namespace SmoothGas;
    (void)machine.UpdateAt(Frame(0, false), cfg, 0.01f, startMs - 10);
    (void)machine.UpdateAt(Frame(0, true), cfg, 0.01f, startMs);
    (void)machine.UpdateAt(Frame(0, false), cfg, 0.01f, startMs + 10);
    (void)machine.UpdateAt(Frame(0, true), cfg, 0.01f, startMs + 20);
    (void)machine.UpdateAt(Frame(0, false), cfg, 0.01f, startMs + 30);
    (void)machine.UpdateAt(Frame(0, true), cfg, 0.01f, startMs + 40);
}

void TestVehicleExitAndStaleOrFocusLossResetCruiseAndPresetHistory() {
    using namespace SmoothGas;

    ConfigData cfg{};
    cfg.inputSource = InputSource::KeyboardOnly;
    cfg.mode = OperationMode::CoastAndCatchUp;
    cfg.doubleTapEnabled = false;
    cfg.tripleTapEnabled = true;
    cfg.tripleTapBehavior = TripleTapBehavior::CyclePresets;
    cfg.presetLevels = {64, 128};

    VehicleControlGate gate;
    GasLogicStateMachine machine;
    (void)gate.Publish(VehicleControlState::Driver, 100, [] {});

    ApplyTripleTap(machine, cfg, 0);
    Require(machine.GetCruiseState() == CruiseState::TriplePreset &&
                machine.GetTelemetry().activePresetIndex == 0,
            "first driver-session triple tap engages the first preset");
    ApplyTripleTap(machine, cfg, 100);
    Require(machine.GetTelemetry().activePresetIndex == 1,
            "preset cycling advances while driver control remains confirmed");

    const VehicleControlTransition exit = gate.Publish(
        VehicleControlState::NotDriver, 200, [&] { machine.EmergencyReset(); });
    Require(exit.resetRequired && machine.GetCruiseState() == CruiseState::None &&
                machine.GetOutputGas() == 0,
            "leaving the driver seat resets active cruise and throttle");

    (void)gate.Publish(VehicleControlState::Driver, 210, [] {});
    ApplyTripleTap(machine, cfg, 300);
    Require(machine.GetCruiseState() == CruiseState::TriplePreset &&
                machine.GetTelemetry().activePresetIndex == 0,
            "preset and tap history do not carry into a later vehicle entry");

    const VehicleControlSnapshot stale = gate.Read(461);
    Require(stale.state == VehicleControlState::Unknown,
            "driver state expires to Unknown when game-thread ticks become stale");
    const VehicleControlTransition refreshed = gate.Publish(
        VehicleControlState::Driver, 461, [&] { machine.EmergencyReset(); });
    Require(refreshed.resetRequired && machine.GetCruiseState() == CruiseState::None,
            "a fresh driver query after a stale interval resets prior cruise history");

    ApplyTripleTap(machine, cfg, 500);
    Require(machine.GetTelemetry().activePresetIndex == 0,
            "stale detection recovery starts with a clean preset cycle");
    const VehicleControlTransition focusLost = gate.Invalidate(
        [&] { machine.OnFocusLost(); });
    Require(focusLost.current == VehicleControlState::Unknown &&
                machine.GetCruiseState() == CruiseState::None &&
                machine.GetOutputGas() == 0,
            "focus loss invalidates cached driver state and clears throttle/cruise");
}

}  // namespace

int main() {
    TestRawGameInputToSmoothedState();
    TestCoastReleaseAndRampSpeed();
    TestRepeatedHeldKeyboardSamplesAdvanceSmoothly();
    TestHybridKeyboardAndCruisePresetOutput();
    TestCruiseLocksThenPresetReplacesCurrentOutput();
    TestGameInputTriggerConversionBounds();
    TestVehicleQueryStateResolution();
    TestVehicleGatePassesNonDriverSamplesThroughExactly();
    TestDriverGatePreservesExistingSmoothingAndRollsBackRapidExit();
    TestVehicleExitAndStaleOrFocusLossResetCruiseAndPresetHistory();
    std::cout << "Gas input tests passed.\n";
    return EXIT_SUCCESS;
}
