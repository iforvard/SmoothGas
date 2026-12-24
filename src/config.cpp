#include "config.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string_view>

#ifndef SI_NO_CONVERSION
#define SI_NO_CONVERSION
#endif
#include "SimpleIni.h"

namespace SmoothGas {
namespace {

constexpr const char* kDefaultFileName = "SmoothGas.ini";

constexpr const char* kSecGeneral = "General";
constexpr const char* kSecSpeed = "Speed";
constexpr const char* kSecTapGestures = "TapGestures";
constexpr const char* kSecOverlay = "Overlay";
constexpr const char* kSecHotkeys = "Hotkeys";
constexpr const char* kSecMenu = "Menu";

std::string_view Trim(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

// Strips inline ';' or '#' comments because SimpleIni keeps trailing comments
// as part of the value string when reading INI files.
std::string StripInlineComment(const char* raw) {
    if (!raw) {
        return {};
    }
    std::string_view sv(raw);
    const std::size_t commentPos = sv.find_first_of(";#");
    if (commentPos != std::string_view::npos) {
        sv = sv.substr(0, commentPos);
    }
    return std::string(Trim(sv));
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) {
            return false;
        }
    }
    return true;
}

int ParseInt(const CSimpleIniA& ini, const char* section, const char* key, int defaultValue) {
    const std::string cleaned = StripInlineComment(ini.GetValue(section, key, nullptr));
    if (cleaned.empty()) {
        return defaultValue;
    }

    char* end = nullptr;
    errno = 0;
    const long parsed = std::strtol(cleaned.c_str(), &end, 0);
    if (errno == ERANGE || end == cleaned.c_str() || *end != '\0') {
        return defaultValue;
    }
    return static_cast<int>(parsed);
}

uint32_t ParseVirtualKey(const CSimpleIniA& ini, const char* section, const char* key, uint32_t defaultValue) {
    const std::string cleaned = StripInlineComment(ini.GetValue(section, key, nullptr));
    if (cleaned.empty()) {
        return defaultValue;
    }

    char* end = nullptr;
    errno = 0;
    const unsigned long parsed = std::strtoul(cleaned.c_str(), &end, 0);
    if (errno == ERANGE || end == cleaned.c_str() || *end != '\0') {
        return defaultValue;
    }
    return static_cast<uint32_t>(parsed & 0xFFu);
}

float ParseFloat(const CSimpleIniA& ini, const char* section, const char* key, float defaultValue) {
    const std::string cleaned = StripInlineComment(ini.GetValue(section, key, nullptr));
    if (cleaned.empty()) {
        return defaultValue;
    }

    char* end = nullptr;
    errno = 0;
    const float parsed = std::strtof(cleaned.c_str(), &end);
    if (errno == ERANGE || end == cleaned.c_str() || *end != '\0' || !std::isfinite(parsed)) {
        return defaultValue;
    }
    return parsed;
}

bool ParseBool(const CSimpleIniA& ini, const char* section, const char* key, bool defaultValue) {
    const std::string cleaned = StripInlineComment(ini.GetValue(section, key, nullptr));
    if (cleaned.empty()) {
        return defaultValue;
    }

    if (EqualsIgnoreCase(cleaned, "true") || cleaned == "1" || EqualsIgnoreCase(cleaned, "yes") || EqualsIgnoreCase(cleaned, "on")) {
        return true;
    }
    if (EqualsIgnoreCase(cleaned, "false") || cleaned == "0" || EqualsIgnoreCase(cleaned, "no") || EqualsIgnoreCase(cleaned, "off")) {
        return false;
    }
    return defaultValue;
}

// Trainer-menu UI language persistence: "en" / "ru". Missing or unknown
// values fall back to the default (English), keeping old configs compatible.
const char* LanguageToIniValue(I18n::Language language) {
    switch (language) {
        case I18n::Language::Russian:
            return "ru";
        case I18n::Language::English:
        default:
            return "en";
    }
}

I18n::Language ParseLanguage(const CSimpleIniA& ini, const char* section, const char* key, I18n::Language defaultValue) {
    const std::string cleaned = StripInlineComment(ini.GetValue(section, key, nullptr));
    if (EqualsIgnoreCase(cleaned, "ru") || EqualsIgnoreCase(cleaned, "russian")) {
        return I18n::Language::Russian;
    }
    if (EqualsIgnoreCase(cleaned, "en") || EqualsIgnoreCase(cleaned, "english")) {
        return I18n::Language::English;
    }
    return defaultValue;
}

std::vector<uint8_t> ParsePresetLevels(const CSimpleIniA& ini, const char* section, const char* key, const std::vector<uint8_t>& defaultLevels) {
    const std::string cleaned = StripInlineComment(ini.GetValue(section, key, nullptr));
    if (cleaned.empty()) {
        return defaultLevels;
    }

    std::vector<uint8_t> result;
    std::string_view remaining(cleaned);
    while (!remaining.empty()) {
        const std::size_t commaPos = remaining.find(',');
        const std::string_view token = Trim(remaining.substr(0, commaPos));
        if (!token.empty()) {
            const std::string tokenStr(token);
            char* end = nullptr;
            errno = 0;
            const long parsed = std::strtol(tokenStr.c_str(), &end, 0);
            if (errno != ERANGE && end != tokenStr.c_str() && *end == '\0') {
                const long clamped = std::clamp(parsed, 1L, 255L);
                result.push_back(static_cast<uint8_t>(clamped));
            }
        }
        if (commaPos == std::string_view::npos) {
            break;
        }
        remaining.remove_prefix(commaPos + 1);
    }

    return result.empty() ? defaultLevels : result;
}

std::string FormatHexByte(uint32_t value) {
    static constexpr char kHexDigits[] = "0123456789ABCDEF";
    const uint8_t byte = static_cast<uint8_t>(value & 0xFFu);
    std::string out = "0x00";
    out[2] = kHexDigits[(byte >> 4) & 0x0Fu];
    out[3] = kHexDigits[byte & 0x0Fu];
    return out;
}

std::string FormatFloat(float value, int precision) {
    char buffer[64] = {};
    std::snprintf(buffer, sizeof(buffer), "%.*f", precision, static_cast<double>(value));
    return std::string(buffer);
}

std::string FormatPresetLevels(const std::vector<uint8_t>& levels) {
    std::ostringstream oss;
    for (std::size_t i = 0; i < levels.size(); ++i) {
        if (i > 0) {
            oss << ',';
        }
        oss << static_cast<int>(levels[i]);
    }
    return oss.str();
}

std::string FormatSiError(SI_Error err) {
    switch (err) {
        case SI_OK:
            return "OK";
        case SI_UPDATED:
            return "Updated";
        case SI_INSERTED:
            return "Inserted";
        case SI_FAIL:
            return "General failure";
        case SI_NOMEM:
            return "Out of memory";
        case SI_FILE:
            return "File I/O error";
        default:
            return "Unknown SimpleIni error";
    }
}

void PopulateIni(CSimpleIniA& ini, const ConfigData& cfg) {
    // [General]
    ini.SetValue(kSecGeneral, "Mode", std::to_string(static_cast<int>(cfg.mode)).c_str(),
                 "; 0 = Coast & Catch-up, 1 = Linear Smooth, 2 = Bypass", true);
    ini.SetValue(kSecGeneral, "InputSource", std::to_string(static_cast<int>(cfg.inputSource)).c_str(),
                 "; 0 = RT Trigger Only, 1 = Keyboard Only, 2 = Both", true);
    ini.SetBoolValue(kSecGeneral, "InterceptControl", cfg.interceptControl,
                 "; false = hidden mode: raw input passthrough (no control interception), HUD hidden. F8 still toggles the menu.", true);
    ini.SetValue(kSecGeneral, "GasKeyVirtualCode", FormatHexByte(cfg.gasKeyVirtualCode).c_str(),
                 "; Default 'W' (0x57). Supports custom keys bound in UI.", true);
    ini.SetValue(kSecGeneral, "SecondaryGasKeyVirtualCode", FormatHexByte(cfg.secondaryGasKeyVirtualCode).c_str(),
                 "; Optional secondary accelerate key (default VK_UP 0x26, 0x00 = disabled).", true);
    ini.SetValue(kSecGeneral, "BrakeKeyVirtualCode", FormatHexByte(cfg.brakeKeyVirtualCode).c_str(),
                 "; Default 'S' (0x53). Supports VK_DOWN (0x28) or custom keys.", true);
    ini.SetValue(kSecGeneral, "TriggerThreshold", std::to_string(cfg.triggerThreshold).c_str(),
                 "; Deadzone cutoff for digital triggers (0-254).", true);

    // [Speed]
    ini.SetValue(kSecSpeed, "RampUpSpeed", FormatFloat(cfg.rampUpSpeed, 1).c_str(),
                 "; Units per second to reach MaxGas (50.0-1000.0).", true);
    ini.SetValue(kSecSpeed, "CoastFallSpeed", FormatFloat(cfg.coastFallSpeed, 1).c_str(),
                 "; Units per second of internal decay during coasting (20.0-500.0).", true);
    ini.SetValue(kSecSpeed, "ReleaseDropSpeed", FormatFloat(cfg.releaseDropSpeed, 1).c_str(),
                 "; Linear drop speed in Mode 1 only (100.0-2000.0).", true);
    ini.SetValue(kSecSpeed, "MaxGas", std::to_string(cfg.maxGas).c_str(),
                 "; Top throttle clamp (1-255).", true);

    // [TapGestures]
    ini.SetBoolValue(kSecTapGestures, "DoubleTapEnabled", cfg.doubleTapEnabled, nullptr, true);
    ini.SetValue(kSecTapGestures, "DoubleTapWindowMs", std::to_string(cfg.doubleTapWindowMs).c_str(),
                 "; Window between 1st and 2nd tap in milliseconds (100-600).", true);
    ini.SetBoolValue(kSecTapGestures, "CancelOnBrake", cfg.cancelOnBrake, nullptr, true);
    ini.SetBoolValue(kSecTapGestures, "TripleTapEnabled", cfg.tripleTapEnabled, nullptr, true);
    ini.SetValue(kSecTapGestures, "TripleTapWindowMs", std::to_string(cfg.tripleTapWindowMs).c_str(),
                 "; Window for seamless triple-tap upgrade in milliseconds (100-600).", true);
    ini.SetValue(kSecTapGestures, "DebounceConfirmationMs", std::to_string(cfg.debounceConfirmationMs).c_str(),
                 "; Confirmation window for 3rd tap upgrade in milliseconds (50-600).", true);
    ini.SetValue(kSecTapGestures, "PresetLevels", FormatPresetLevels(cfg.presetLevels).c_str(),
                 "; Comma-separated preset cruise throttle levels (1-255).", true);
    ini.SetValue(kSecTapGestures, "TripleTapBehavior", std::to_string(static_cast<int>(cfg.tripleTapBehavior)).c_str(),
                 "; 0 = Cycle through list, 1 = Fixed slot.", true);

    // [Overlay]
    ini.SetBoolValue(kSecOverlay, "ShowOverlay", cfg.showOverlay, nullptr, true);
    ini.SetValue(kSecOverlay, "Skin", std::to_string(static_cast<int>(cfg.skin)).c_str(),
                 "; 0 = Bar, 1 = Dial Gauge, 2 = Rally Arc, 3 = Minimal Badge.", true);
    ini.SetValue(kSecOverlay, "PositionX", FormatFloat(cfg.positionX, 1).c_str(), nullptr, true);
    ini.SetValue(kSecOverlay, "PositionY", FormatFloat(cfg.positionY, 1).c_str(), nullptr, true);
    ini.SetValue(kSecOverlay, "Scale", FormatFloat(cfg.scale, 2).c_str(),
                 "; HUD scale multiplier (0.5-2.0).", true);
    ini.SetValue(kSecOverlay, "Alpha", FormatFloat(cfg.alpha, 2).c_str(),
                 "; HUD opacity (0.1-1.0).", true);
    ini.SetValue(kSecOverlay, "Units", std::to_string(static_cast<int>(cfg.units)).c_str(),
                 "; 0 = RAW (0-255), 1 = Percentage (0-100%).", true);

    // [Hotkeys]
    ini.SetValue(kSecHotkeys, "ToggleMenuKey", FormatHexByte(cfg.toggleMenuKey).c_str(),
                 "; Default VK_F8 (0x77).", true);
    ini.SetValue(kSecHotkeys, "EmergencyDisengageKey", FormatHexByte(cfg.emergencyDisengageKey).c_str(),
                 "; Default VK_ESCAPE (0x1B). Set to 0x00 to disable kill-switch hotkey.", true);

    // [Menu]
    ini.SetValue(kSecMenu, "MenuFontScale", FormatFloat(cfg.menuFontScale, 2).c_str(),
                 "; ImGui font scale while the trainer menu is open (0.8-3.0). Higher = TV-friendly.", true);
    ini.SetValue(kSecMenu, "NavInitialDelayMs", std::to_string(cfg.navInitialDelayMs).c_str(),
                 "; Hold-to-repeat initial delay in milliseconds (50-1000).", true);
    ini.SetValue(kSecMenu, "NavRepeatRateMs", std::to_string(cfg.navRepeatRateMs).c_str(),
                 "; Repeat interval while a direction is held in milliseconds (20-500).", true);
    ini.SetValue(kSecMenu, "Language", LanguageToIniValue(cfg.language),
                 "; Trainer menu UI language: en = English, ru = Russian. Applies immediately to the whole menu.", true);
}

void ReadIni(const CSimpleIniA& ini, ConfigData& cfg) {
    // [General]
    cfg.mode = static_cast<OperationMode>(ParseInt(ini, kSecGeneral, "Mode", static_cast<int>(cfg.mode)));
    cfg.inputSource = static_cast<InputSource>(ParseInt(ini, kSecGeneral, "InputSource", static_cast<int>(cfg.inputSource)));
    cfg.interceptControl = ParseBool(ini, kSecGeneral, "InterceptControl", cfg.interceptControl);
    cfg.gasKeyVirtualCode = ParseVirtualKey(ini, kSecGeneral, "GasKeyVirtualCode", cfg.gasKeyVirtualCode);
    cfg.secondaryGasKeyVirtualCode = ParseVirtualKey(ini, kSecGeneral, "SecondaryGasKeyVirtualCode", cfg.secondaryGasKeyVirtualCode);
    cfg.brakeKeyVirtualCode = ParseVirtualKey(ini, kSecGeneral, "BrakeKeyVirtualCode", cfg.brakeKeyVirtualCode);
    cfg.triggerThreshold = ParseInt(ini, kSecGeneral, "TriggerThreshold", cfg.triggerThreshold);

    // [Speed]
    cfg.rampUpSpeed = ParseFloat(ini, kSecSpeed, "RampUpSpeed", cfg.rampUpSpeed);
    cfg.coastFallSpeed = ParseFloat(ini, kSecSpeed, "CoastFallSpeed", cfg.coastFallSpeed);
    cfg.releaseDropSpeed = ParseFloat(ini, kSecSpeed, "ReleaseDropSpeed", cfg.releaseDropSpeed);
    cfg.maxGas = ParseInt(ini, kSecSpeed, "MaxGas", cfg.maxGas);

    // [TapGestures]
    cfg.doubleTapEnabled = ParseBool(ini, kSecTapGestures, "DoubleTapEnabled", cfg.doubleTapEnabled);
    cfg.doubleTapWindowMs = ParseInt(ini, kSecTapGestures, "DoubleTapWindowMs", cfg.doubleTapWindowMs);
    cfg.cancelOnBrake = ParseBool(ini, kSecTapGestures, "CancelOnBrake", cfg.cancelOnBrake);
    cfg.tripleTapEnabled = ParseBool(ini, kSecTapGestures, "TripleTapEnabled", cfg.tripleTapEnabled);
    cfg.tripleTapWindowMs = ParseInt(ini, kSecTapGestures, "TripleTapWindowMs", cfg.tripleTapWindowMs);
    cfg.debounceConfirmationMs = ParseInt(ini, kSecTapGestures, "DebounceConfirmationMs", cfg.debounceConfirmationMs);
    cfg.presetLevels = ParsePresetLevels(ini, kSecTapGestures, "PresetLevels", cfg.presetLevels);
    cfg.tripleTapBehavior = static_cast<TripleTapBehavior>(
        ParseInt(ini, kSecTapGestures, "TripleTapBehavior", static_cast<int>(cfg.tripleTapBehavior)));

    // [Overlay]
    cfg.showOverlay = ParseBool(ini, kSecOverlay, "ShowOverlay", cfg.showOverlay);
    cfg.skin = static_cast<OverlaySkin>(ParseInt(ini, kSecOverlay, "Skin", static_cast<int>(cfg.skin)));
    cfg.positionX = ParseFloat(ini, kSecOverlay, "PositionX", cfg.positionX);
    cfg.positionY = ParseFloat(ini, kSecOverlay, "PositionY", cfg.positionY);
    cfg.scale = ParseFloat(ini, kSecOverlay, "Scale", cfg.scale);
    cfg.alpha = ParseFloat(ini, kSecOverlay, "Alpha", cfg.alpha);
    cfg.units = static_cast<OverlayUnits>(ParseInt(ini, kSecOverlay, "Units", static_cast<int>(cfg.units)));

    // [Hotkeys]
    cfg.toggleMenuKey = ParseVirtualKey(ini, kSecHotkeys, "ToggleMenuKey", cfg.toggleMenuKey);
    cfg.emergencyDisengageKey = ParseVirtualKey(ini, kSecHotkeys, "EmergencyDisengageKey", cfg.emergencyDisengageKey);

    // [Menu]
    cfg.menuFontScale = ParseFloat(ini, kSecMenu, "MenuFontScale", cfg.menuFontScale);
    cfg.navInitialDelayMs = ParseInt(ini, kSecMenu, "NavInitialDelayMs", cfg.navInitialDelayMs);
    cfg.navRepeatRateMs = ParseInt(ini, kSecMenu, "NavRepeatRateMs", cfg.navRepeatRateMs);
    cfg.language = ParseLanguage(ini, kSecMenu, "Language", cfg.language);
}

}  // namespace

ConfigManager::ConfigManager()
    : configPath_(kDefaultFileName),
      data_(),
      activeMode_(static_cast<int>(data_.mode)) {}

ConfigManager& ConfigManager::Instance() {
    static ConfigManager instance;
    return instance;
}

void ConfigManager::SetConfigPath(const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    configPath_ = path.empty() ? std::filesystem::path(kDefaultFileName) : path;
}

std::filesystem::path ConfigManager::GetConfigPath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return configPath_;
}

bool ConfigManager::LoadConfig(bool* outCreatedDefault) {
    if (outCreatedDefault) {
        *outCreatedDefault = false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    lastError_.clear();

    std::error_code ec;
    const bool exists = std::filesystem::exists(configPath_, ec);
    if (ec) {
        lastError_ = "Failed to inspect config path: " + ec.message();
        return false;
    }

    if (!exists) {
        data_ = ConfigData{};
        Sanitize(data_);
        activeMode_.store(static_cast<int>(data_.mode), std::memory_order_release);

        if (configPath_.has_parent_path()) {
            std::filesystem::create_directories(configPath_.parent_path(), ec);
            if (ec) {
                lastError_ = "Failed to create config directory: " + ec.message();
                return false;
            }
        }

        CSimpleIniA ini;
        ini.SetUnicode(true);
        PopulateIni(ini, data_);
        const SI_Error saveRc = ini.SaveFile(configPath_.c_str(), false);
        if (saveRc < 0) {
            lastError_ = "Failed to generate default SmoothGas.ini: " + FormatSiError(saveRc);
            return false;
        }

        if (outCreatedDefault) {
            *outCreatedDefault = true;
        }
        return true;
    }

    CSimpleIniA ini;
    ini.SetUnicode(true);
    const SI_Error loadRc = ini.LoadFile(configPath_.c_str());
    if (loadRc < 0) {
        lastError_ = "Failed to load SmoothGas.ini: " + FormatSiError(loadRc);
        return false;
    }

    ConfigData loaded{};
    ReadIni(ini, loaded);
    Sanitize(loaded);

    data_ = std::move(loaded);
    activeMode_.store(static_cast<int>(data_.mode), std::memory_order_release);
    return true;
}

bool ConfigManager::SaveConfig() const {
    std::lock_guard<std::mutex> lock(mutex_);
    lastError_.clear();

    std::error_code ec;
    if (configPath_.has_parent_path()) {
        std::filesystem::create_directories(configPath_.parent_path(), ec);
        if (ec) {
            lastError_ = "Failed to create config directory: " + ec.message();
            return false;
        }
    }

    CSimpleIniA ini;
    ini.SetUnicode(true);

    // Load existing file first when present so unrelated user comments are preserved.
    if (std::filesystem::exists(configPath_, ec) && !ec) {
        (void)ini.LoadFile(configPath_.c_str());
    }

    PopulateIni(ini, data_);
    const SI_Error saveRc = ini.SaveFile(configPath_.c_str(), false);
    if (saveRc < 0) {
        lastError_ = "Failed to save SmoothGas.ini: " + FormatSiError(saveRc);
        return false;
    }

    return true;
}

void ConfigManager::RestoreDefaults() {
    std::lock_guard<std::mutex> lock(mutex_);
    data_ = ConfigData{};
    Sanitize(data_);
    activeMode_.store(static_cast<int>(data_.mode), std::memory_order_release);
    lastError_.clear();
}

ConfigData ConfigManager::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_;
}

void ConfigManager::Update(const std::function<void(ConfigData&)>& mutator) {
    if (!mutator) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    mutator(data_);
    Sanitize(data_);
    activeMode_.store(static_cast<int>(data_.mode), std::memory_order_release);
}

OperationMode ConfigManager::GetMode() const noexcept {
    const int value = activeMode_.load(std::memory_order_acquire);
    return static_cast<OperationMode>(std::clamp(value, 0, 2));
}

void ConfigManager::SetMode(OperationMode mode) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const int clamped = std::clamp(static_cast<int>(mode), 0, 2);
    data_.mode = static_cast<OperationMode>(clamped);
    activeMode_.store(clamped, std::memory_order_release);
}

std::string ConfigManager::GetLastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastError_;
}

void ConfigManager::Sanitize(ConfigData& cfg) {
    cfg.mode = static_cast<OperationMode>(std::clamp(static_cast<int>(cfg.mode), 0, 2));
    cfg.inputSource = static_cast<InputSource>(std::clamp(static_cast<int>(cfg.inputSource), 0, 2));
    cfg.gasKeyVirtualCode &= 0xFFu;
    cfg.secondaryGasKeyVirtualCode &= 0xFFu;
    cfg.brakeKeyVirtualCode &= 0xFFu;
    cfg.triggerThreshold = std::clamp(cfg.triggerThreshold, 0, 254);

    if (!std::isfinite(cfg.rampUpSpeed)) {
        cfg.rampUpSpeed = 260.0f;
    }
    if (!std::isfinite(cfg.coastFallSpeed)) {
        cfg.coastFallSpeed = 110.0f;
    }
    if (!std::isfinite(cfg.releaseDropSpeed)) {
        cfg.releaseDropSpeed = 600.0f;
    }
    cfg.rampUpSpeed = std::clamp(cfg.rampUpSpeed, 50.0f, 1000.0f);
    cfg.coastFallSpeed = std::clamp(cfg.coastFallSpeed, 20.0f, 500.0f);
    cfg.releaseDropSpeed = std::clamp(cfg.releaseDropSpeed, 100.0f, 2000.0f);
    cfg.maxGas = std::clamp(cfg.maxGas, 1, 255);

    cfg.doubleTapWindowMs = std::clamp(cfg.doubleTapWindowMs, 100, 600);
    cfg.tripleTapWindowMs = std::clamp(cfg.tripleTapWindowMs, 100, 600);
    cfg.debounceConfirmationMs = std::clamp(cfg.debounceConfirmationMs, 50, 600);
    cfg.tripleTapBehavior = static_cast<TripleTapBehavior>(std::clamp(static_cast<int>(cfg.tripleTapBehavior), 0, 1));

    if (cfg.presetLevels.empty()) {
        cfg.presetLevels = {64, 128, 192, 255};
    } else {
        for (uint8_t& level : cfg.presetLevels) {
            level = static_cast<uint8_t>(std::clamp<int>(level, 1, 255));
        }
    }

    cfg.skin = static_cast<OverlaySkin>(std::clamp(static_cast<int>(cfg.skin), 0, 3));
    if (!std::isfinite(cfg.positionX)) {
        cfg.positionX = 120.0f;
    }
    if (!std::isfinite(cfg.positionY)) {
        cfg.positionY = 820.0f;
    }
    if (!std::isfinite(cfg.scale)) {
        cfg.scale = 1.0f;
    }
    if (!std::isfinite(cfg.alpha)) {
        cfg.alpha = 0.85f;
    }
    cfg.scale = std::clamp(cfg.scale, 0.5f, 2.0f);
    cfg.alpha = std::clamp(cfg.alpha, 0.1f, 1.0f);
    cfg.units = static_cast<OverlayUnits>(std::clamp(static_cast<int>(cfg.units), 0, 1));

    cfg.toggleMenuKey &= 0xFFu;
    cfg.emergencyDisengageKey &= 0xFFu;

    if (!std::isfinite(cfg.menuFontScale)) {
        cfg.menuFontScale = 1.4f;
    }
    cfg.menuFontScale = std::clamp(cfg.menuFontScale, 0.8f, 3.0f);
    cfg.navInitialDelayMs = std::clamp(cfg.navInitialDelayMs, 50, 1000);
    cfg.navRepeatRateMs = std::clamp(cfg.navRepeatRateMs, 20, 500);
    cfg.language = static_cast<I18n::Language>(std::clamp(
        static_cast<int>(cfg.language),
        0,
        static_cast<int>(I18n::Language::Count) - 1));
}

bool LoadConfig(bool* outCreatedDefault) {
    return ConfigManager::Instance().LoadConfig(outCreatedDefault);
}

bool SaveConfig() {
    return ConfigManager::Instance().SaveConfig();
}

}  // namespace SmoothGas
