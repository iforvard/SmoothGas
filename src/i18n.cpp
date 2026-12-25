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
    "Save failed: ",

    // Help-panel main-screen item descriptions
    "Decides how the gas reacts when you press it. Smooth modes ramp power up gently and bring it back down gently when you let go. Direct mode skips the smoothing and passes your input straight to the car. Try both styles and keep whichever feels most natural.",
    "Controls whether SmoothGas takes over the gas input from the game. When it is on, the mod shapes the throttle and shows its own on-screen readout. When it is off, the game receives your raw input exactly as-is and the readout hides itself. The menu key still opens this menu in both cases.",
    "Chooses which device presses the gas: the gamepad trigger, the keyboard, or both at once. Switching the source changes which keys and buttons are listened to. Pick the one you actually use while driving so spare inputs never interfere.",
    "Lets you pick which keyboard keys accelerate, accelerate a second time, and brake. Click a key row, then press the key you want - Esc cancels the capture. The brake key always cancels cruise control and drops the gas to zero.",
    "Sets how fast the gas builds up and how fast it falls back. Longer times feel smooth and easy to control; shorter times feel sharp and instant. The sliders show real seconds, so you can read the feel from a distance.",
    "Turns quick key taps into cruise presets: tap twice for one level, tap three times for another. You can enable each gesture, set how fast the taps must happen, and choose what triple-tap does. Great for hands-free speed changes while driving.",
    "Holds the fixed gas levels that tap gestures jump to. Each preset is a share of full gas, with 1 to 8 levels. Raise a preset for stronger jumps, lower it for gentler ones. The reset button restores the classic 25/50/75/100% levels.",
    "Controls the on-screen gas readout: whether it shows, what shape it has, where it sits, how big and how transparent it is. Change any of these to fit your screen and taste. The readout never blocks the game - it just draws over it.",
    "Lets you choose the key that opens this menu and a separate panic key that instantly cancels everything. Pick any F1-F12 key for the menu, and any key for the emergency switch. If anything ever feels wrong, the panic key drops the gas to zero immediately.",
    "Two safety knobs: how far the gamepad trigger must be pressed before gas starts, and the ceiling on how much gas the mod can ever send. Raise the ceiling for full power, lower it for a gentler top speed. The threshold ignores tiny accidental trigger movements.",
    "Switches the whole menu between English and Russian. The change is instant - every label and description flips at once. Your choice is saved with the rest of the settings.",
    "One-tap utility buttons. Reset the gas to zero, restore all factory settings, force an emergency stop, or save your current settings to disk. Nothing here changes the game itself - only how SmoothGas behaves.",

    // Operation Mode
    "This is the heart of the mod: the rule that shapes how gas grows while you hold the input and shrinks when you release it. Changing the mode changes the whole feel of driving. Left/Right cycles through the three styles.",
    "Smooth throttle plus gentle coast: gas ramps up gradually while held, and when you release it the level drifts down slowly instead of snapping to zero. Feels the most lifelike and is the default.",
    "Smooth throttle plus quick release: gas ramps up gradually, but dropping back to zero is fast and decisive. Good when you want control but an immediate stop.",
    "No smoothing at all: whatever you press is sent to the car instantly, exactly like the raw game. Use it when you want pure, unfiltered response.",

    // Intercept Control
    "The master switch for the mod. On: SmoothGas processes your gas input and shows its readout. Off: everything passes straight to the game and the readout hides. Turning it off also resets the gas to zero right away.",

    // Input Source
    "Decides which device is listened to for gas: the gamepad trigger only, the keyboard only, or both together. Switch it to match what you actually press while driving.",
    "Only the gamepad trigger drives the gas. Keyboard presses are ignored entirely, so typing never interferes with driving.",
    "Only keyboard keys drive the gas. The gamepad trigger is ignored, useful when a controller is connected but you play with keys.",
    "Both the gamepad trigger and the keyboard keys drive the gas at once. Handy when you switch between controller and keyboard mid-run.",

    // Key Bindings
    "The main keyboard key that pushes the gas. Click this row, then press the key you want - it is captured immediately. Esc cancels the capture without changing anything.",
    "An optional second accelerate key, useful for left-handed layouts. It behaves exactly like the main key. Clear it if you never use a second key.",
    "The cancel key. Pressing it instantly stops cruise control and drops the gas to zero, no matter what else is happening. Keep it somewhere you can hit quickly.",

    // Throttle Response
    "How many seconds the gas takes to climb from zero to full while you hold it. Lower means faster, sharper acceleration; higher means slower, smoother build-up. The slider reads real seconds.",
    "How many seconds the gas takes to fall back to zero after you let go. Lower snaps it down quickly; higher lets it drift down gently. The exact range depends on your operation mode.",

    // Tap Gestures
    "Turning this on makes a quick double tap of the gas key jump the cruise to a preset level instead of holding it. Turn it off to disable the gesture completely.",
    "Turning this on makes a quick triple tap of the gas key act on your cruise presets. Turn it off to disable the gesture completely.",
    "How many milliseconds you have to make the second tap after the first. Shorter means you must tap quickly; longer is more forgiving. 280 ms is a comfortable middle ground.",
    "How many milliseconds you have to land the third tap after the second. Same idea as the double-tap window: shorter is stricter, longer is friendlier.",
    "A short waiting period after a gesture before it counts, so accidental jitters don't trigger it. Longer means fewer false triggers but slightly slower response.",
    "When on, pressing the brake key cancels any active cruise gesture and zeroes the gas. When off, the brake key is ignored by the gesture system. Keeping it on is the safe choice.",
    "Decides what a triple tap does: step through the preset list one level at a time, or always jump to the first preset. Cycling is great for gradual speed changes; the fixed slot is great for a single favorite level.",
    "Each triple tap moves to the next preset level, wrapping around at the end. Tap repeatedly to walk up or down the preset list smoothly.",
    "Every triple tap jumps straight to the first preset, no matter where you are. Simple and predictable when you only ever use one level.",

    // Cruise Presets
    "Each preset is a fixed gas level that tap gestures jump to. The number beside it shows the share of full gas. Raise a preset for a stronger jump, lower it for a gentler one.",
    "Adds one more preset slot, up to eight total. The new slot starts at a middle level you can then tune. Useful when you want more steps in your tap gestures.",
    "Removes the last preset slot, keeping at least one. Handy for trimming a list down to just the levels you actually use.",
    "Restores the four classic preset levels: 25, 50, 75 and 100 percent. Use it whenever your list gets messy and you want the familiar starting point back.",
    "Type the preset levels directly as comma-separated numbers, e.g. 64,128,192,255, then press Apply. Fast way to paste a whole list; values are clamped to 1-255 and the list is capped at eight slots.",

    // Overlay
    "Shows or hides the on-screen gas readout. Hiding it keeps the game screen completely clean; showing it lets you watch the throttle level live while driving.",
    "The visual shape of the gas readout: a linear bar, a dial gauge, a rally-style arc, or a minimal badge. Switch skins to match your taste; the numbers inside stay the same.",
    "A straight horizontal bar that fills as the gas rises. The clearest, most old-school readout - easy to read at a glance.",
    "A round gauge with a needle sweeping as the gas changes. The most car-like look, and the default skin.",
    "A sweeping arc, like a rally dashboard curve. Bold and sporty, great for a cockpit-style setup.",
    "A tiny, quiet badge that shows just the number. Best when you want the information without any visual noise.",
    "Where the readout sits horizontally, in pixels from the left edge. Raise it to move right, lower it to move left. Dragging works while the menu is open too.",
    "Where the readout sits vertically, in pixels from the top edge. Raise it to move down, lower it to move up. Pick a corner that stays out of your way.",
    "How big the readout is drawn, from half size up to double. Bigger is easier to read from far away; smaller keeps the screen tidy.",
    "How transparent the readout is, from almost see-through to fully solid. Lower it so the readout barely interferes with the game view; raise it for maximum visibility.",
    "What numbers the readout shows: raw gas units from 0 to 255, or a friendly 0-100 percent. Percent is easier to read at a glance; raw matches the mod's internal scale.",
    "The readout shows plain gas units from 0 to 255 - the same scale the mod works with internally.",
    "The readout shows a friendly percentage from 0 to 100. Easiest to read while driving.",

    // Hotkeys
    "The key that opens and closes this menu. Cycle through F1 to F12 and pick whichever key your hand reaches easily. Changing it takes effect immediately.",
    "Right now this key opens and closes the menu - press it any time, menu open or closed.",
    "The panic key. Press it any time and cruise control is cancelled and the gas drops to zero instantly. Pick a key you can hit without looking, and keep it separate from your driving keys.",

    // Advanced Limits
    "How far the gamepad trigger must be pressed before the gas starts moving. Higher ignores light, accidental touches; lower reacts to the slightest press. Zero means any touch counts.",
    "The ceiling on how much gas the mod can send, as a percentage. Lower it for a gentler top speed; raise it to 100% for full power.",

    // Language
    "The language every label and description is drawn in. Switching flips the entire menu instantly, and the choice is saved with your settings.",
    "The whole menu is shown in English right now.",
    "The whole menu is shown in Russian right now.",

    // System
    "Drops the gas level to zero right now, without touching any settings. Useful if the car seems to hold throttle unexpectedly.",
    "Puts every setting back to its factory value. Nothing is written to disk until you save, so you can still adjust before committing.",
    "The manual panic button: cancels cruise control and zeroes the gas instantly. Same effect as the kill-switch hotkey.",
    "Writes all current settings to SmoothGas.ini so they survive restarts. Do this after any change you want to keep."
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
    "Ошибка сохранения: ",

    // Help-panel main-screen item descriptions
    "Определяет, как газ реагирует на нажатие. Плавные режимы нарастают мягко и плавно возвращаются, когда вы отпускаете клавишу. Прямой режим убирает сглаживание и передаёт нажатие машине как есть. Попробуйте оба стиля и оставьте тот, что приятнее.",
    "Отвечает за то, берёт ли SmoothGas управление газом на себя. Когда включено, мод сглаживает газ и показывает свой индикатор на экране. Когда выключено, игра получает ваш ввод как есть, а индикатор скрывается. Меню всё равно открывается клавишей в обоих случаях.",
    "Выбирает, какое устройство нажимает газ: триггер геймпада, клавиатура или оба сразу. Смена источника меняет то, какие клавиши и кнопки слушаются. Выберите то, что вы реально нажимаете за рулём, чтобы лишние нажатия не мешали.",
    "Позволяет выбрать, какие клавиши клавиатуры ускоряют, ускоряют повторно и тормозят. Нажмите строку клавиши, затем нужную клавишу — Esc отменяет захват. Клавиша тормоза всегда отменяет круиз и сбрасывает газ в ноль.",
    "Задаёт, как быстро газ набирается и как быстро падает. Длинные значения — плавные и удобные; короткие — резкие и мгновенные. Слайдеры показывают реальные секунды, поэтому ощущение читается издалека.",
    "Превращает быстрые нажатия в пресеты круиза: двойное касание — один уровень, тройное — другой. Можно включить каждый жест, задать скорость нажатий и выбрать поведение тройного касания. Удобно для смены скорости без рук за рулём.",
    "Хранит фиксированные уровни газа, на которые переключаются жесты касаний. Каждый пресет — это доля полного газа, от 1 до 8 уровней. Поднимите пресет для более сильных скачков, опустите для мягких. Кнопка сброса возвращает классические 25/50/75/100%.",
    "Управляет индикатором газа на экране: виден ли он, какой формы, где стоит, какого размера и прозрачности. Меняйте что угодно под свой экран и вкус. Индикатор не мешает игре — он просто рисуется поверх неё.",
    "Позволяет выбрать клавишу, открывающую это меню, и отдельную аварийную клавишу, которая мгновенно отменяет всё. Для меню подойдёт любая F1–F12, для аварии — любая клавиша. Если что-то пойдёт не так, аварийная клавиша сразу сбросит газ в ноль.",
    "Два регулируемых параметра: насколько сильно нужно нажать триггер геймпада, прежде чем газ начнёт расти, и верхний предел газа. Поднимите предел для полной мощности, опустите для более мягкой верхней скорости. Порог игнорирует случайные микро-нажатия триггера.",
    "Переключает всё меню между English и Русский. Изменение мгновенное — все надписи и описания меняются сразу. Выбор сохраняется вместе с остальными настройками.",
    "Полезные кнопки в один клик. Сбросить газ в ноль, вернуть заводские настройки, принудительно остановиться или сохранить настройки на диск. Здесь ничего не меняется в игре — только в поведении SmoothGas.",

    // Operation Mode
    "Это сердце мода: правило, которое формирует, как газ растёт, пока вы держите нажатие, и убывает, когда отпускаете. Смена режима меняет общее ощущение от езды. Влево/Вправо переключают три стиля.",
    "Плавный газ плюс мягкий сброс: газ нарастает постепенно, а при отпускании плавно уходит вниз вместо резкого нуля. Ощущается наиболее реалистично, это режим по умолчанию.",
    "Плавный газ плюс быстрый сброс: газ нарастает постепенно, но падает в ноль быстро и чётко. Подходит, когда нужен контроль, но немедленная остановка.",
    "Совсем без сглаживания: что вы нажимаете, машина получает мгновенно, как в чистой игре. Используйте, когда нужна полностью прямая реакция.",

    // Intercept Control
    "Главный рубильник мода. Включено: SmoothGas обрабатывает газ и показывает индикатор. Выключено: всё идёт прямо в игру, индикатор скрывается. При выключении газ сразу сбрасывается в ноль.",

    // Input Source
    "Решает, какое устройство слушается для газа: только триггер геймпада, только клавиатура или оба сразу. Переключайте под то, что вы реально нажимаете за рулём.",
    "Газом управляет только триггер геймпада. Нажатия клавиш полностью игнорируются, поэтому набор текста не мешает езде.",
    "Газом управляют только клавиши клавиатуры. Триггер геймпада игнорируется — полезно, когда контроллер подключён, но вы играете с клавиатуры.",
    "Газом управляют и триггер геймпада, и клавиши одновременно. Удобно, когда вы переключаетесь между контроллером и клавиатурой на ходу.",

    // Key Bindings
    "Главная клавиша клавиатуры, которая даёт газ. Нажмите строку, затем нужную клавишу — она захватывается сразу. Esc отменяет захват без изменений.",
    "Необязательная вторая клавиша ускорения — удобна для схем с левой рукой. Работает точно как основная клавиша. Очистите её, если вторая клавиша не нужна.",
    "Клавиша отмены. Нажатие мгновенно останавливает круиз и сбрасывает газ в ноль, что бы ни происходило. Держите её там, куда можно дотянуться быстро.",

    // Throttle Response
    "Сколько секунд нужно газу, чтобы подняться от нуля до максимума при удержании. Меньше — быстрее и резче; больше — медленнее и плавнее. Слайдер показывает реальные секунды.",
    "Сколько секунд нужно газу, чтобы упасть в ноль после отпускания. Меньше — резко; больше — плавно. Точный диапазон зависит от режима работы.",

    // Tap Gestures
    "Включает жест: быстрое двойное касание клавиши газа переключает круиз на пресетный уровень вместо удержания. Выключите, чтобы полностью отключить жест.",
    "Включает жест: быстрое тройное касание клавиши газа действует на пресеты круиза. Выключите, чтобы полностью отключить жест.",
    "Сколько миллисекунд есть на второе касание после первого. Меньше — нужно нажимать быстро; больше — прощает ошибки. 280 мс — комфортная середина.",
    "Сколько миллисекунд есть на третье касание после второго. Та же идея, что у окна двойного касания: меньше — строже, больше — дружелюбнее.",
    "Короткая выдержка после жеста прежде чем он засчитается, чтобы случайные дрожания его не вызывали. Дольше — меньше ложных срабатываний, но отклик чуть медленнее.",
    "Когда включено, клавиша тормоза отменяет активный жест круиза и обнуляет газ. Когда выключено, жесты игнорируют тормоз. Включённое положение — безопасный выбор.",
    "Решает, что делает тройное касание: шаг по списку пресетов по одному уровню или всегда прыжок к первому пресету. Цикл удобен для плавной смены скорости; фиксированный слот — для одного любимого уровня.",
    "Каждое тройное касание переходит к следующему уровню пресета, замыкая круг в конце. Нажимайте подряд, чтобы плавно идти вверх или вниз по списку пресетов.",
    "Каждое тройное касание прыгает сразу к первому пресету, где бы вы ни находились. Просто и предсказуемо, если вы используете только один уровень.",

    // Cruise Presets
    "Каждый пресет — фиксированный уровень газа, на который переключаются жесты. Число рядом показывает долю полного газа. Поднимите пресет для более сильного скачка, опустите для мягкого.",
    "Добавляет ещё один слот пресета, всего до восьми. Новый слот начинается с среднего уровня, который потом можно настроить. Полезно, когда нужны дополнительные шаги жестов.",
    "Убирает последний слот пресетов, оставляя хотя бы один. Удобно, когда нужно урезать список до тех уровней, что вы реально используете.",
    "Восстанавливает четыре классических уровня: 25, 50, 75 и 100 процентов. Возвращайтесь к нему, когда список запутался и нужен привычный старт.",
    "Введите уровни пресетов прямо через запятую, например 64,128,192,255, и нажмите Применить. Быстрый способ вставить весь список; значения ограничены 1–255, а список — восемью слотами.",

    // Overlay
    "Показывает или скрывает индикатор газа на экране. Скрытый — экран полностью чистый; видимый — можно следить за уровнем газа прямо во время езды.",
    "Визуальная форма индикатора: линейная полоса, циферблат, раллийная дуга или мини-бейдж. Меняйте облик под вкус — цифры внутри остаются теми же.",
    "Прямая горизонтальная полоса, которая заполняется по мере роста газа. Самый понятный классический индикатор — читается с одного взгляда.",
    "Круглый прибор со стрелкой, которая движется при изменении газа. Самый автомобильный вид и облик по умолчанию.",
    "Размашистая дуга, как на раллийной панели. Смелый спортивный вид, отлично подходит для гоночной обстановки.",
    "Крошечный тихий бейдж, показывающий только число. Лучший вариант, когда нужна информация без визуального шума.",
    "Где индикатор стоит по горизонтали, в пикселях от левого края. Поднимите — вправо, опустите — влево. Перетаскивание мышью тоже работает, пока меню открыто.",
    "Где индикатор стоит по вертикали, в пикселях от верхнего края. Поднимите — вниз, опустите — вверх. Выберите угол, который не мешает обзору.",
    "Насколько крупно рисуется индикатор: от половинного до двойного размера. Крупнее — читается издалека; мельче — экран аккуратнее.",
    "Насколько прозрачен индикатор: от почти невидимого до полностью плотного. Ниже — индикатор почти не мешает обзору; выше — максимальная видность.",
    "Какие числа показывает индикатор: сырые единицы газа 0–255 или понятные 0–100 процентов. Проценты читаются быстрее; сырые значения совпадают с внутренней шкалой мода.",
    "Индикатор показывает сырые единицы газа от 0 до 255 — та же шкала, с которой мод работает внутри.",
    "Индикатор показывает понятный процент от 0 до 100. Проще всего читать во время езды.",

    // Hotkeys
    "Клавиша, которая открывает и закрывает это меню. Пройдитесь по F1–F12 и выберите ту, куда рука дотягивается легко. Смена действует сразу.",
    "Сейчас именно эта клавиша открывает и закрывает меню — нажимайте её в любой момент, при открытом или закрытом меню.",
    "Аварийная клавиша. Нажмите её в любой момент — круиз отменяется, газ мгновенно падает в ноль. Выберите клавишу, которую можно нажать не глядя, и держите подальше от ездовых клавиш.",

    // Advanced Limits
    "Насколько сильно нужно нажать триггер геймпада, прежде чем газ пойдёт. Выше — игнорируются лёгкие случайные касания; ниже — реакция на малейшее нажатие. Ноль — считается любое касание.",
    "Потолок того, сколько газа мод может отправить, в процентах. Ниже — более мягкая верхняя скорость; поднимите до 100% для полной мощности.",

    // Language
    "Язык, на котором рисуются все надписи и описания. Переключение мгновенно меняет всё меню, а выбор сохраняется вместе с настройками.",
    "Всё меню сейчас показано на английском.",
    "Всё меню сейчас показано на русском.",

    // System
    "Мгновенно сбрасывает уровень газа в ноль, не трогая настройки. Полезно, если машина почему-то держит газ.",
    "Возвращает все настройки к заводским значениям. На диск ничего не пишется, пока вы не сохраните, поэтому можно ещё подкрутить перед сохранением.",
    "Ручная аварийная кнопка: отменяет круиз и мгновенно обнуляет газ. Тот же эффект, что у аварийной клавиши.",
    "Записывает все текущие настройки в SmoothGas.ini, чтобы они пережили перезапуск. Делайте это после любых изменений, которые хотите сохранить."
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
