#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <utility>

namespace SmoothGas {

enum class VehicleControlState : uint8_t {
    Unknown = 0,
    NotDriver = 1,
    Driver = 2,
};

struct VehicleControlSnapshot {
    VehicleControlState state = VehicleControlState::Unknown;
    uint64_t generation = 0;
};

struct VehicleControlTransition {
    VehicleControlState previous = VehicleControlState::Unknown;
    VehicleControlState current = VehicleControlState::Unknown;
    bool changed = false;
    bool resetRequired = false;
};

struct VehicleQueryResult {
    bool apiAvailable = false;
    bool playerPedAvailable = false;
    bool inVehicleQueryAvailable = false;
    bool vehicleQueryAvailable = false;
    bool driverSeatQueryAvailable = false;
    bool isInVehicle = false;
    uint64_t playerPedLow = 0;
    uint64_t playerPedHigh = 0;
    uint64_t vehicleLow = 0;
    uint64_t vehicleHigh = 0;
    uint64_t driverPedLow = 0;
    uint64_t driverPedHigh = 0;
};

inline VehicleControlState ResolveVehicleControlState(const VehicleQueryResult& query) noexcept {
    if (!query.apiAvailable || !query.playerPedAvailable ||
        !query.inVehicleQueryAvailable || !query.vehicleQueryAvailable ||
        (query.playerPedLow == 0 && query.playerPedHigh == 0)) {
        return VehicleControlState::Unknown;
    }

    const bool hasVehicle = query.vehicleLow != 0 || query.vehicleHigh != 0;
    if (!query.isInVehicle) {
        return hasVehicle ? VehicleControlState::Unknown : VehicleControlState::NotDriver;
    }
    if (!hasVehicle || !query.driverSeatQueryAvailable) {
        return VehicleControlState::Unknown;
    }

    return query.driverPedLow == query.playerPedLow &&
                   query.driverPedHigh == query.playerPedHigh
        ? VehicleControlState::Driver
        : VehicleControlState::NotDriver;
}

class VehicleControlGate {
public:
    static constexpr uint64_t kMaxStateAgeMs = 250;

    VehicleControlSnapshot Read(uint64_t nowMs) const noexcept {
        const uint64_t generationBefore = generation_.load(std::memory_order_acquire);
        const VehicleControlState published =
            state_.load(std::memory_order_acquire);
        const uint64_t updatedAt = updatedAtMs_.load(std::memory_order_acquire);
        const uint64_t generationAfter = generation_.load(std::memory_order_acquire);

        if (generationBefore != generationAfter) {
            return {};
        }
        if (published == VehicleControlState::Driver &&
            (updatedAt == 0 || nowMs < updatedAt || nowMs - updatedAt > kMaxStateAgeMs)) {
            return {VehicleControlState::Unknown, generationAfter};
        }
        return {published, generationAfter};
    }

    template <typename Reset>
    VehicleControlTransition Publish(
        VehicleControlState next,
        uint64_t nowMs,
        Reset&& reset
    ) noexcept(noexcept(std::forward<Reset>(reset)())) {
        std::lock_guard<std::mutex> lock(writerMutex_);

        const VehicleControlState previousPublished =
            state_.load(std::memory_order_relaxed);
        const uint64_t previousUpdatedAt = updatedAtMs_.load(std::memory_order_relaxed);
        const bool previousWasStale =
            previousPublished == VehicleControlState::Driver &&
            (previousUpdatedAt == 0 || nowMs < previousUpdatedAt ||
             nowMs - previousUpdatedAt > kMaxStateAgeMs);
        const VehicleControlState previousEffective = previousWasStale
            ? VehicleControlState::Unknown
            : previousPublished;
        const bool resetRequired =
            previousPublished == VehicleControlState::Driver &&
            (next != VehicleControlState::Driver || previousWasStale);
        const bool changed = previousEffective != next || previousWasStale;

        if (previousPublished != next || previousWasStale) {
            generation_.fetch_add(1, std::memory_order_acq_rel);
        }
        state_.store(next, std::memory_order_release);
        updatedAtMs_.store(nowMs, std::memory_order_release);
        if (resetRequired) {
            std::forward<Reset>(reset)();
        }

        return {previousEffective, next, changed, resetRequired};
    }

    template <typename Reset>
    VehicleControlTransition Invalidate(
        Reset&& reset
    ) noexcept(noexcept(std::forward<Reset>(reset)())) {
        std::lock_guard<std::mutex> lock(writerMutex_);

        const VehicleControlState previous = state_.load(std::memory_order_relaxed);
        generation_.fetch_add(1, std::memory_order_acq_rel);
        state_.store(VehicleControlState::Unknown, std::memory_order_release);
        updatedAtMs_.store(0, std::memory_order_release);
        std::forward<Reset>(reset)();
        return {previous, VehicleControlState::Unknown,
                previous != VehicleControlState::Unknown, true};
    }

    template <typename Sample, typename Apply, typename StillCurrent>
    static bool ApplyOnlyWhenDriver(
        const VehicleControlSnapshot& snapshot,
        Sample& sample,
        Apply&& apply,
        StillCurrent&& stillCurrent
    ) {
        static_assert(std::is_copy_constructible_v<Sample> &&
                      std::is_copy_assignable_v<Sample>);
        if (snapshot.state != VehicleControlState::Driver) {
            return false;
        }

        const Sample original = sample;
        std::forward<Apply>(apply)(sample);
        if (!std::forward<StillCurrent>(stillCurrent)(snapshot)) {
            sample = original;
            return false;
        }
        return true;
    }

private:
    mutable std::mutex writerMutex_;
    std::atomic<VehicleControlState> state_{VehicleControlState::Unknown};
    std::atomic<uint64_t> generation_{0};
    std::atomic<uint64_t> updatedAtMs_{0};
};

}  // namespace SmoothGas
