#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "i18n.h"

namespace SmoothGas {

enum class OperationMode : int {
    CoastAndCatchUp = 0,
    LinearSmooth = 1,
    Bypass = 2
};

enum class InputSource : int {
    GamepadOnly = 0,
    KeyboardOnly = 1,
    Hybrid = 2
};

enum class TripleTapBehavior : int {
    CyclePresets = 0,
    FixedSlot = 1
};

enum class OverlaySkin : int {
    LinearBar = 0,
    DialGauge = 1,
    RallyArc = 2,
    MinimalBadge = 3
};

enum class OverlayUnits : int {
    Raw = 0,
    Percentage = 1
};

struct ConfigData {
    // [General]
    OperationMode mode = OperationMode::CoastAndCatchUp;
    InputSource inputSource = InputSource::Hybrid;
    bool interceptControl = true;                 // false = hidden mode: raw input passthrough, HUD hidden
    uint32_t gasKeyVirtualCode = 0x57;           // Default 'W'
    uint32_t secondaryGasKeyVirtualCode = 0x26;  // Default VK_UP (0 = disabled)
    uint32_t brakeKeyVirtualCode = 0x53;         // Default 'S'
    int triggerThreshold = 128;                  // Range: 0..254

    // [Speed]
    float rampUpSpeed = 260.0f;                  // Range: 50.0..1000.0 units/sec
    float coastFallSpeed = 110.0f;               // Range: 20.0..500.0 units/sec
    float releaseDropSpeed = 600.0f;             // Range: 100.0..2000.0 units/sec
    int maxGas = 255;                            // Range: 1..255

    // [TapGestures]
    bool doubleTapEnabled = true;
    int doubleTapWindowMs = 280;                 // Range: 100..600 ms
    bool cancelOnBrake = true;
    bool tripleTapEnabled = true;
    int tripleTapWindowMs = 280;                 // Range: 100..600 ms
    int debounceConfirmationMs = 220;            // Range: 50..600 ms
    std::vector<uint8_t> presetLevels = {64, 128, 192, 255};
    TripleTapBehavior tripleTapBehavior = TripleTapBehavior::CyclePresets;

    // [Overlay]
    bool showOverlay = true;
    OverlaySkin skin = OverlaySkin::DialGauge;
    float positionX = 120.0f;
    float positionY = 820.0f;
    float scale = 1.0f;                          // Range: 0.5..2.0
    float alpha = 0.85f;                         // Range: 0.1..1.0
    OverlayUnits units = OverlayUnits::Raw;

    // [Hotkeys]
    uint32_t toggleMenuKey = 0x77;               // Default VK_F8
    uint32_t emergencyDisengageKey = 0x1B;       // Default VK_ESCAPE (0 = disabled)

    // [Menu]
    float menuFontScale = 1.4f;                  // Range: 0.8..3.0 — ImGui font scale while the menu is open (TV readability)
    int navInitialDelayMs = 350;                 // Range: 50..1000 — hold-to-repeat initial delay in milliseconds
    int navRepeatRateMs = 90;                    // Range: 20..500 — repeat interval while a direction is held in milliseconds
    I18n::Language language = I18n::Language::English;  // Trainer-menu UI language ("en"/"ru" in SmoothGas.ini)
};

// Thread-safe configuration manager backed by SimpleIni.
// All INI serialization and dynamic containers (e.g., presetLevels) are mutex-guarded.
// Active mode is mirrored in an atomic for lock-free access on input-hook threads.
class ConfigManager {
public:
    static ConfigManager& Instance();

    ConfigManager(const ConfigManager&) = delete;
    ConfigManager& operator=(const ConfigManager&) = delete;

    void SetConfigPath(const std::filesystem::path& path);
    std::filesystem::path GetConfigPath() const;

    // Loads configuration from disk. If SmoothGas.ini does not exist, restores
    // defaults and auto-generates the file on disk.
    bool LoadConfig(bool* outCreatedDefault = nullptr);

    // Persists current configuration to SmoothGas.ini using SimpleIni.
    bool SaveConfig() const;

    // Resets in-memory configuration to defaults without writing to disk.
    void RestoreDefaults();

    // Returns a thread-safe copy of the full configuration snapshot.
    ConfigData GetSnapshot() const;

    // Applies a validated, mutex-guarded update to the in-memory configuration.
    void Update(const std::function<void(ConfigData&)>& mutator);

    // Lock-free atomic read of the active operation mode.
    OperationMode GetMode() const noexcept;

    // Updates the active operation mode (synced to atomic mirror).
    void SetMode(OperationMode mode) noexcept;

    // Returns the last error description (empty if the previous operation succeeded).
    std::string GetLastError() const;

    // Clamps and validates all configuration fields to safe bounds.
    static void Sanitize(ConfigData& cfg);

private:
    ConfigManager();

    mutable std::mutex mutex_;
    std::filesystem::path configPath_;
    ConfigData data_;
    std::atomic<int> activeMode_;
    mutable std::string lastError_;
};

// Convenience wrappers matching the specification interface.
bool LoadConfig(bool* outCreatedDefault = nullptr);
bool SaveConfig();

}  // namespace SmoothGas
