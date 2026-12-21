#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "vehicle_detection.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

#include "vehicle_control_gate.h"

namespace SmoothGas::VehicleDetection {
namespace {

constexpr uint64_t kPlayerPedId = 0x6471F11FF69D8A77ull;
constexpr uint64_t kIsPedInAnyVehicle = 0xE2DA35F466854298ull;
constexpr uint64_t kGetVehiclePedIsUsing = 0xE5D157829F6B52FEull;
constexpr uint64_t kGetPedInVehicleSeat = 0x8F49AC9944BF22DDull;

struct ScriptEntity {
    uint64_t low = 0;
    uint64_t high = 0;

    bool IsValid() const noexcept {
        return low != 0 || high != 0;
    }
};

static_assert(sizeof(ScriptEntity) == 16);

// These export signatures and script-fiber rules match the ViceHook SDK's
// sdk/vicehook/inc/main.h contract used by Kerosene.
using ScriptRegisterFn = void (*)(HMODULE, void (*)());
using ScriptUnregisterFn = void (*)(HMODULE);
using ScriptWaitFn = void (*)(DWORD);
using NativeInitFn = void (*)(uint64_t);
using NativePush64Fn = void (*)(uint64_t);
using NativeCallFn = uint64_t* (*)();
using NativeExistsFn = BOOL (*)(uint64_t);

struct ViceHookApi {
    ScriptRegisterFn scriptRegister = nullptr;
    ScriptUnregisterFn scriptUnregister = nullptr;
    ScriptWaitFn scriptWait = nullptr;
    NativeInitFn nativeInit = nullptr;
    NativePush64Fn nativePush64 = nullptr;
    NativeCallFn nativeCall = nullptr;
    NativeExistsFn nativeExists = nullptr;
};

ViceHookApi g_api;
HMODULE g_module = nullptr;
std::atomic<bool> g_running{false};
std::atomic<bool> g_registered{false};
std::mutex g_loggerMutex;
InputHook::LogCallback g_logger;
bool g_queryFailureReported = false;

void LogMsg(const char* level, const std::string& message) {
    InputHook::LogCallback logger;
    {
        std::lock_guard<std::mutex> lock(g_loggerMutex);
        logger = g_logger;
    }
    if (logger) {
        logger(level, message);
    }
}

template <typename T>
void PushNativeArgument(const T& value) {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 16);
    if constexpr (sizeof(T) <= 8) {
        uint64_t cell = 0;
        std::memcpy(&cell, &value, sizeof(T));
        g_api.nativePush64(cell);
    } else {
        uint64_t cells[2] = {};
        std::memcpy(cells, &value, sizeof(T));
        g_api.nativePush64(cells[0]);
        g_api.nativePush64(cells[1]);
    }
}

template <typename Result, typename... Args>
std::optional<Result> Invoke(uint64_t id, const Args&... args) {
    g_api.nativeInit(id);
    (PushNativeArgument(args), ...);
    const uint64_t* result = g_api.nativeCall();
    if (result == nullptr) {
        return std::nullopt;
    }

    Result value{};
    std::memcpy(&value, result, sizeof(Result));
    return value;
}

bool NativeApiAvailable() {
    constexpr std::array<uint64_t, 4> ids = {
        kPlayerPedId,
        kIsPedInAnyVehicle,
        kGetVehiclePedIsUsing,
        kGetPedInVehicleSeat,
    };
    for (const uint64_t id : ids) {
        if (g_api.nativeExists(id) == FALSE) {
            return false;
        }
    }
    return true;
}

VehicleQueryResult QueryDriverState() {
    VehicleQueryResult query{};
    query.apiAvailable = NativeApiAvailable();
    if (!query.apiAvailable) {
        return query;
    }

    const auto player = Invoke<ScriptEntity>(kPlayerPedId);
    if (!player.has_value() || !player->IsValid()) {
        return query;
    }
    query.playerPedAvailable = true;
    query.playerPedLow = player->low;
    query.playerPedHigh = player->high;

    constexpr int kFalse = 0;
    const auto inVehicle = Invoke<int>(
        kIsPedInAnyVehicle, *player, kFalse, kFalse, kFalse);
    if (!inVehicle.has_value()) {
        return query;
    }
    query.inVehicleQueryAvailable = true;
    query.isInVehicle = *inVehicle != 0;

    const auto vehicle = Invoke<ScriptEntity>(kGetVehiclePedIsUsing, *player, kFalse);
    if (!vehicle.has_value()) {
        return query;
    }
    query.vehicleQueryAvailable = true;
    query.vehicleLow = vehicle->low;
    query.vehicleHigh = vehicle->high;

    if (query.isInVehicle && vehicle->IsValid()) {
        constexpr int kDriverSeat = -1;
        const auto driver = Invoke<ScriptEntity>(kGetPedInVehicleSeat, *vehicle, kDriverSeat);
        if (!driver.has_value()) {
            return query;
        }
        query.driverSeatQueryAvailable = true;
        query.driverPedLow = driver->low;
        query.driverPedHigh = driver->high;
    }

    return query;
}

void ScriptMain() {
    g_queryFailureReported = false;
    while (g_running.load(std::memory_order_acquire)) {
        const VehicleQueryResult query = QueryDriverState();
        const VehicleControlState next = ResolveVehicleControlState(query);
        InputHook::PublishVehicleControlState(next);

        if (next == VehicleControlState::Unknown && !g_queryFailureReported) {
            LogMsg("WARN", "ViceHook vehicle query is unavailable or returned an invalid result; throttle remains unmodified.");
            g_queryFailureReported = true;
        } else if (next != VehicleControlState::Unknown) {
            g_queryFailureReported = false;
        }

        g_api.scriptWait(0);
    }
}

template <typename T>
T ResolveExport(HMODULE module, const char* name) {
    return reinterpret_cast<T>(GetProcAddress(module, name));
}

}  // namespace

bool Initialize(HMODULE module, InputHook::LogCallback logger) {
    {
        std::lock_guard<std::mutex> lock(g_loggerMutex);
        g_logger = std::move(logger);
    }

    HMODULE viceHook = GetModuleHandleW(L"vicehook.dll");
    if (viceHook == nullptr) {
        LogMsg("WARN", "ViceHook is not loaded; vehicle detection is unavailable and throttle input will pass through unchanged.");
        return false;
    }

    g_api.scriptRegister = ResolveExport<ScriptRegisterFn>(viceHook, "scriptRegister");
    g_api.scriptUnregister = ResolveExport<ScriptUnregisterFn>(viceHook, "scriptUnregister");
    g_api.scriptWait = ResolveExport<ScriptWaitFn>(viceHook, "scriptWait");
    g_api.nativeInit = ResolveExport<NativeInitFn>(viceHook, "nativeInit");
    g_api.nativePush64 = ResolveExport<NativePush64Fn>(viceHook, "nativePush64");
    g_api.nativeCall = ResolveExport<NativeCallFn>(viceHook, "nativeCall");
    g_api.nativeExists = ResolveExport<NativeExistsFn>(viceHook, "nativeExists");

    if (g_api.scriptRegister == nullptr || g_api.scriptUnregister == nullptr ||
        g_api.scriptWait == nullptr || g_api.nativeInit == nullptr ||
        g_api.nativePush64 == nullptr || g_api.nativeCall == nullptr ||
        g_api.nativeExists == nullptr) {
        g_api = {};
        LogMsg("WARN", "ViceHook is missing required script/native exports; vehicle detection is unavailable and throttle input will pass through unchanged.");
        return false;
    }

    g_module = module;
    g_running.store(true, std::memory_order_release);
    g_api.scriptRegister(g_module, &ScriptMain);
    g_registered.store(true, std::memory_order_release);
    LogMsg("INFO", "Vehicle detection registered on the ViceHook game script thread.");
    return true;
}

void Shutdown() {
    g_running.store(false, std::memory_order_release);
    if (g_registered.exchange(false, std::memory_order_acq_rel)) {
        g_api.scriptUnregister(g_module);
    }
    g_module = nullptr;
}

}  // namespace SmoothGas::VehicleDetection
