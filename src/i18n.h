#pragma once

namespace SmoothGas::I18n {

// Supported trainer-menu UI languages. English is the default, so existing
// behaviour is unchanged for users who never touch the language option.
enum class Language : int {
    English = 0,
    Russian = 1,
    Count = 2
};

// Identifiers for every user-visible trainer-menu string. The per-language
// tables in i18n.cpp are indexed by this enum and must stay in sync (a
// static_assert in i18n.cpp enforces the table size).
enum class TextId : int {
    // Main-screen item labels (order matches the MainItem enum).
    MainOperationMode,
    MainInterceptControl,
    MainInputSource,
    MainKeyBindings,
    MainThrottleResponse,
    MainTapGestures,
    MainCruisePresets,
    MainOverlay,
    MainHotkeys,
    MainAdvancedLimits,
    MainLanguage,
    MainSystem,

    // Main-screen per-item description hint lines.
    DescOperationMode,
    DescInterceptControl,
    DescInputSource,
    DescKeyBindings,
    DescThrottleResponse,
    DescTapGestures,
    DescCruisePresets,
    DescOverlay,
    DescHotkeys,
    DescAdvancedLimits,
    DescLanguage,
    DescSystem,

    // Navigation hint lines and window title.
    NavMainHint,
    NavEditHint,
    WindowTitle,

    // Operation Mode edit screen.
    RowMode,
    ModeSmoothCoast,
    ModeSmoothRelease,
    ModeDirect,

    // Intercept Control edit screen.
    RowInterceptControl,
    StatusHiddenMode,
    StatusInterceptEnabled,

    // Input Source edit screen.
    SourceGamepadOnly,
    SourceKeyboardOnly,
    SourceHybrid,

    // Key Bindings edit screen and shared key-picker capture strings.
    RowPrimaryThrottleKey,
    TipPrimaryThrottleKey,
    RowSecondaryThrottleKey,
    TipSecondaryThrottleKey,
    RowBrakeKey,
    TipBrakeKey,
    KeyPickerWaiting,
    StatusPressKeyToBind,
    ButtonClear,
    StatusKeyBound,
    StatusKeyBindingCancelled,

    // Throttle Response edit screen.
    RowAccelerationTime,
    RowReleaseTime,

    // Tap Gestures edit screen.
    RowEnableDoubleTap,
    RowEnableTripleTap,
    RowDoubleTapWindow,
    RowTripleTapWindow,
    RowDebounceConfirmation,
    RowCancelOnBrake,
    BehaviorCycleList,
    BehaviorFixedSlot,
    RowTripleTapBehavior,

    // Cruise Presets edit screen.
    PresetWord,
    ButtonRemove,
    ActionAddPreset,
    ActionRemoveLastPreset,
    ActionResetPresets,
    StatusPresetsReset,
    LabelRawCsv,
    InputRawCsv,
    ButtonApplyCsv,
    StatusCsvApplied,
    StatusCsvInvalid,

    // Overlay edit screen.
    RowShowOverlay,
    SkinLinearBar,
    SkinDialGauge,
    SkinRallyArc,
    SkinMinimalBadge,
    RowSkin,
    RowPositionX,
    RowPositionY,
    RowScale,
    RowAlpha,
    RowUnits,

    // Hotkeys edit screen.
    RowToggleMenuKey,
    StatusMenuToggleKeySet,
    RowKillSwitch,
    TipKillSwitch,

    // Advanced Limits edit screen.
    RowTriggerThreshold,
    RowMaxThrottle,

    // Language edit screen.
    StatusLanguageSet,

    // System edit screen and WndProc status messages.
    ActionResetThrottle,
    StatusThrottleReset,
    ActionRestoreDefaults,
    StatusDefaultsRestored,
    ActionEmergencyDisengage,
    StatusEmergencyDisengage,
    StatusEmergencyHotkey,
    ActionSaveConfig,
    StatusConfigSaved,
    StatusSaveFailed,

    // -----------------------------------------------------------------------
    // Help-panel descriptions: large, plain-language texts shown beside the
    // trainer menu while hovering/focusing an item. One long description per
    // main-screen item, plus a description for every edit-screen row and an
    // effect text for every cycle-row value. The short Desc* hint lines above
    // stay unchanged; these are the deeper, side-panel versions.
    // -----------------------------------------------------------------------

    // Main-screen item help-panel descriptions.
    HelpMainOperationMode,
    HelpMainInterceptControl,
    HelpMainInputSource,
    HelpMainKeyBindings,
    HelpMainThrottleResponse,
    HelpMainTapGestures,
    HelpMainCruisePresets,
    HelpMainOverlay,
    HelpMainHotkeys,
    HelpMainAdvancedLimits,
    HelpMainLanguage,
    HelpMainSystem,

    // Operation Mode edit screen: row description + per-mode value effects.
    HelpRowMode,
    HelpValueModeSmoothCoast,
    HelpValueModeSmoothRelease,
    HelpValueModeDirect,

    // Intercept Control edit screen: toggle row description.
    HelpRowInterceptControl,

    // Input Source edit screen: row description + per-source value effects.
    HelpRowInputSource,
    HelpValueSourceGamepadOnly,
    HelpValueSourceKeyboardOnly,
    HelpValueSourceHybrid,

    // Key Bindings edit screen: extended descriptions of the 3 key-picker rows.
    HelpRowPrimaryThrottleKey,
    HelpRowSecondaryThrottleKey,
    HelpRowBrakeKey,

    // Throttle Response edit screen: the 2 slider rows.
    HelpRowAccelerationTime,
    HelpRowReleaseTime,

    // Tap Gestures edit screen: 7 rows + triple-tap behavior value effects.
    HelpRowEnableDoubleTap,
    HelpRowEnableTripleTap,
    HelpRowDoubleTapWindow,
    HelpRowTripleTapWindow,
    HelpRowDebounceConfirmation,
    HelpRowCancelOnBrake,
    HelpRowTripleTapBehavior,
    HelpValueBehaviorCycleList,
    HelpValueBehaviorFixedSlot,

    // Cruise Presets edit screen: preset sliders, actions, raw CSV field.
    HelpRowPreset,
    HelpRowAddPreset,
    HelpRowRemoveLastPreset,
    HelpRowResetPresets,
    HelpRowRawCsv,

    // Overlay edit screen: 7 rows + skin/units value effects.
    HelpRowShowOverlay,
    HelpRowSkin,
    HelpValueSkinLinearBar,
    HelpValueSkinDialGauge,
    HelpValueSkinRallyArc,
    HelpValueSkinMinimalBadge,
    HelpRowPositionX,
    HelpRowPositionY,
    HelpRowScale,
    HelpRowAlpha,
    HelpRowUnits,
    HelpValueUnitsRaw,
    HelpValueUnitsPercent,

    // Hotkeys edit screen: menu-key cycle (current-value effect) + kill switch.
    HelpRowToggleMenuKey,
    HelpValueMenuKeyNow,
    HelpRowKillSwitch,

    // Advanced Limits edit screen: the 2 slider rows.
    HelpRowTriggerThreshold,
    HelpRowMaxThrottle,

    // Language edit screen: row description + per-language value effects.
    HelpRowLanguage,
    HelpValueLanguageEnglish,
    HelpValueLanguageRussian,

    // System edit screen: the 4 action buttons.
    HelpRowResetThrottle,
    HelpRowRestoreDefaults,
    HelpRowEmergencyDisengage,
    HelpRowSaveConfig,

    Count
};

// Sets the active UI language; applies immediately to the whole menu.
void SetLanguage(Language lang) noexcept;

// Returns the active UI language.
Language GetLanguage() noexcept;

// Returns the localized string for a TextId in the active language.
// Out-of-range ids return an empty string.
const char* T(TextId id) noexcept;

// Returns a language's native name ("English" / "Русский"), used for the
// language selector list so both options are always recognizable.
const char* LanguageNativeName(Language lang) noexcept;

}  // namespace SmoothGas::I18n
