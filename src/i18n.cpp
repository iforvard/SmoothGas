#include "i18n.h"

#include <atomic>
#include <cstddef>

namespace SmoothGas::I18n {
namespace {

// Per-language string tables indexed by TextId. The English table mirrors the
// original hard-coded menu text exactly, so the default UI is unchanged.
// Both tables must have exactly TextId::Count entries (static_assert below).
constexpr const char* kEnglish[] = {
    // Main-screen item labels
    "Operation Mode",
    "Intercept Control (Hidden Mode)",
    "Input Source",
    "Key Bindings",
    "Throttle Response",
    "Tap Gestures",
    "Cruise Presets",
    "Overlay",
    "Hotkeys",
    "Advanced Limits",
    "Language",
    "System Actions",

    // Main-screen description hints
    "How throttle ramps up while held and falls back after release.",
    "Off hides the script: raw input passthrough, no HUD. The toggle key still opens this menu.",
    "Choose which devices drive throttle: gamepad trigger, keyboard, or both.",
    "Rebind accelerate / brake keys. Activate starts capture; Esc cancels it.",
    "Set acceleration and release times in seconds (readable across a room).",
    "Enable double/triple-tap cruise gestures and their timing windows.",
    "Edit cruise preset throttle levels (1-255) used by triple-tap upgrades.",
    "HUD overlay visibility, skin, position, scale, alpha, and units.",
    "Menu toggle key (F1-F12) and the emergency disengage kill-switch key.",
    "Controller trigger deadzone and the maximum throttle clamp.",
    "Choose the trainer menu interface language: English or Русский.",
    "Reset throttle, restore defaults, emergency disengage, save config.",

    // Navigation hints and window title
    "Arrows / D-pad: move  -  Enter or A: open  -  Esc or B: close menu",
    "Up/Down: row  -  Left/Right: adjust  -  Enter/A: activate  -  Esc/B: back",
    "SmoothGas - Throttle Controller",

    // Operation Mode
    "Mode",
    "Smooth throttle + gradual coast",
    "Smooth throttle + gradual release",
    "Direct throttle (no smoothing)",

    // Intercept Control
    "Intercept Control (hidden mode)",
    "Hidden mode: raw input passthrough, HUD hidden. F8 still toggles this menu.",
    "Control interception re-enabled.",

    // Input Source
    "Gamepad RT Only",
    "Keyboard Only",
    "Hybrid (Both)",

    // Key Bindings and key-picker capture
    "Primary Throttle Key",
    "Primary keyboard accelerate key (default: W).",
    "Secondary Throttle Key",
    "Optional secondary keyboard accelerate key (default: Up Arrow).",
    "Brake / Cancel Key",
    "Cancels active cruise control and zeroes throttle unconditionally (default: S).",
    "Press any key... (ESC cancels)",
    "Press any key to bind (Esc cancels).",
    "Clear",
    "Key bound",
    "Key binding cancelled.",

    // Throttle Response
    "Acceleration time (0-100%)",
    "Release time (100-0%)",

    // Tap Gestures
    "Enable Double-Tap",
    "Enable Triple-Tap",
    "Double-Tap Window (ms)",
    "Triple-Tap Window (ms)",
    "Debounce Confirmation (ms)",
    "Cancel on Brake",
    "Cycle Through List",
    "Fixed Slot (Preset 1)",
    "Triple-Tap Behavior",

    // Cruise Presets
    "Preset",
    "Remove",
    "Add Preset",
    "Remove Last Preset",
    "Reset Presets (25/50/75/100%)",
    "Presets reset to 64, 128, 192, 255.",
    "Raw CSV (mouse)",
    "Raw CSV",
    "Apply CSV",
    "Updated preset levels from CSV.",
    "Invalid CSV preset list.",

    // Overlay
    "Show Overlay",
    "Linear Bar",
    "Dial Gauge",
    "Rally Arc",
    "Minimal Badge",
    "Skin",
    "Position X",
    "Position Y",
    "Scale",
    "Alpha",
    "Units",

    // Hotkeys
    "Toggle Menu Key",
    "Menu toggle key set to",
    "Kill-Switch Hotkey",
    "Emergency disengage hotkey to immediately cancel cruise and zero throttle.",

    // Advanced Limits
    "Controller trigger threshold",
    "Maximum throttle",

    // Language
    "Language updated.",

    // System
    "Reset Throttle to 0",
    "Throttle register reset to 0.",
    "Restore Defaults",
    "Defaults restored (not yet saved to disk).",
    "Emergency Disengage",
    "Emergency disengage executed.",
    "Emergency disengage triggered.",
    "Save Config (SmoothGas.ini)",
    "Saved configuration to SmoothGas.ini.",
    "Save failed: "
};

constexpr const char* kRussian[] = {
    // Main-screen item labels
    "Режим работы",
    "Перехват управления (скрытый режим)",
    "Источник ввода",
    "Назначение клавиш",
    "Отклик газа",
    "Жесты касаний",
    "Пресеты круиз-контроля",
    "HUD-оверлей",
    "Горячие клавиши",
    "Расширенные лимиты",
    "Язык",
    "Системные действия",

    // Main-screen description hints
    "Как газ нарастает при удержании и падает после отпускания.",
    "Выключено скрывает скрипт: ввод проходит напрямую, HUD скрыт. Клавиша меню всё равно открывает его.",
    "Выберите, какие устройства управляют газом: триггер геймпада, клавиатура или оба.",
    "Переназначьте клавиши ускорения / тормоза. Активация запускает захват; Esc отменяет его.",
    "Задайте время разгона и спада в секундах (читается издалека).",
    "Включите жесты двойного/тройного касания и их временные окна.",
    "Редактируйте уровни пресетов круиза (1-255), используемые тройным касанием.",
    "Видимость HUD, облик, позиция, масштаб, прозрачность и единицы.",
    "Клавиша меню (F1-F12) и аварийная клавиша отключения.",
    "Мёртвая зона триггера контроллера и верхний предел газа.",
    "Выберите язык интерфейса меню: English или Русский.",
    "Сброс газа, восстановление настроек, аварийное отключение, сохранение конфига.",

    // Navigation hints and window title
    "Стрелки / D-pad: перемещение  -  Enter или A: открыть  -  Esc или B: закрыть меню",
    "Вверх/Вниз: строка  -  Влево/Вправо: изменение  -  Enter/A: активировать  -  Esc/B: назад",
    "SmoothGas - Контроль газа",

    // Operation Mode
    "Режим",
    "Плавный газ + плавный спад",
    "Плавный газ + плавный сброс",
    "Прямой газ (без сглаживания)",

    // Intercept Control
    "Перехват управления (скрытый режим)",
    "Скрытый режим: ввод проходит напрямую, HUD скрыт. F8 по-прежнему открывает это меню.",
    "Перехват управления снова включён.",

    // Input Source
    "Только геймпад (RT)",
    "Только клавиатура",
    "Гибрид (оба)",

    // Key Bindings and key-picker capture
    "Основная клавиша газа",
    "Основная клавиша ускорения с клавиатуры (по умолчанию: W).",
    "Дополнительная клавиша газа",
    "Необязательная дополнительная клавиша ускорения (по умолчанию: стрелка вверх).",
    "Клавиша тормоза / отмены",
    "Безусловно отменяет активный круиз и обнуляет газ (по умолчанию: S).",
    "Нажмите любую клавишу... (ESC отменяет)",
    "Нажмите клавишу для назначения (Esc отменяет).",
    "Очистить",
    "Клавиша назначена",
    "Назначение клавиши отменено.",

    // Throttle Response
    "Время разгона (0-100%)",
    "Время спада (100-0%)",

    // Tap Gestures
    "Включить двойное касание",
    "Включить тройное касание",
    "Окно двойного касания (мс)",
    "Окно тройного касания (мс)",
    "Подтверждение антидребезга (мс)",
    "Отмена при тормозе",
    "По списку (цикл)",
    "Фиксированный слот (пресет 1)",
    "Поведение тройного касания",

    // Cruise Presets
    "Пресет",
    "Удалить",
    "Добавить пресет",
    "Удалить последний пресет",
    "Сбросить пресеты (25/50/75/100%)",
    "Пресеты сброшены к 64, 128, 192, 255.",
    "Прямой CSV (мышью)",
    "Прямой CSV",
    "Применить CSV",
    "Уровни пресетов обновлены из CSV.",
    "Некорректный список пресетов в CSV.",

    // Overlay
    "Показывать оверлей",
    "Линейная полоса",
    "Циферблат",
    "Раллийная дуга",
    "Мини-бейдж",
    "Облик",
    "Позиция X",
    "Позиция Y",
    "Масштаб",
    "Прозрачность",
    "Единицы",

    // Hotkeys
    "Клавиша меню",
    "Клавиша меню назначена на",
    "Аварийная клавиша",
    "Аварийная клавиша для немедленной отмены круиза и обнуления газа.",

    // Advanced Limits
    "Порог триггера контроллера",
    "Максимальный газ",

    // Language
    "Язык интерфейса обновлён.",

    // System
    "Сбросить газ в 0",
    "Регистр газа сброшен в 0.",
    "Восстановить настройки",
    "Настройки восстановлены (ещё не сохранены на диск).",
    "Аварийное отключение",
    "Аварийное отключение выполнено.",
    "Аварийное отключение сработало.",
    "Сохранить конфиг (SmoothGas.ini)",
    "Конфигурация сохранена в SmoothGas.ini.",
    "Ошибка сохранения: "
};

static_assert(sizeof(kEnglish) / sizeof(kEnglish[0]) ==
                  static_cast<std::size_t>(TextId::Count),
              "kEnglish table size must match TextId::Count");
static_assert(sizeof(kRussian) / sizeof(kRussian[0]) ==
                  static_cast<std::size_t>(TextId::Count),
              "kRussian table size must match TextId::Count");

std::atomic<int> g_language{static_cast<int>(Language::English)};

}  // namespace

void SetLanguage(Language lang) noexcept {
    g_language.store(static_cast<int>(lang), std::memory_order_release);
}

Language GetLanguage() noexcept {
    return static_cast<Language>(g_language.load(std::memory_order_acquire));
}

const char* T(TextId id) noexcept {
    const int index = static_cast<int>(id);
    if (index < 0 || index >= static_cast<int>(TextId::Count)) {
        return "";
    }
    return (GetLanguage() == Language::Russian) ? kRussian[index] : kEnglish[index];
}

const char* LanguageNativeName(Language lang) noexcept {
    switch (lang) {
        case Language::Russian:
            return "Русский";
        case Language::English:
        default:
            return "English";
    }
}

}  // namespace SmoothGas::I18n
