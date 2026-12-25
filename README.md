# SmoothGas ASI Mod

SmoothGas is a standalone Windows x64 `.asi` plugin that adds smooth analog throttle emulation, cruise-control tap gestures, an in-game Dear ImGui trainer menu, and a customizable throttle HUD overlay for digital triggers and keyboard acceleration.

## Key Features

- **Zero Memory Offsets**: Operates strictly as an OS-level input pre-processing adapter by intercepting GameInput gamepad readings (with XInput `XInputGetState` / `XInputGetStateEx` as a fallback) and DirectX 12 `IDXGISwapChain` APIs (`Present` / `Present1` / `ResizeBuffers`). No static or dynamic game-memory signatures or pointers are used.
- **Digital-to-Analog Throttle Pipeline**:
  - **Coast & Catch-up (Default)**: Smooth throttle ramp-up on press and a configurable smooth fall on release so re-engaging throttle resumes seamlessly.
  - **Linear Smooth**: Ramps up and drops down synchronously with throttle release.
  - **Bypass**: Direct 1:1 raw trigger passthrough.
  - The trainer menu shows acceleration and release times in seconds instead of internal rate units; the release control applies to the selected smooth mode.
- **Multi-Source Input Aggregation**:
  - Supports **Gamepad RT Only**, **Keyboard Only**, or **Hybrid (Both)**.
  - Configurable primary (`W`), optional secondary (`Up Arrow`), and brake/cancel (`S`) virtual keys via interactive Key-Pickers.
- **Tap-Gesture Cruise Control & Safety**:
  - **Double-Tap (`LOCK`)**: Instant current-throttle lock (default `<= 280 ms`).
  - **Triple-Tap (`PRESET [N]`)**: Seamless upgrade within `DebounceConfirmationMs` (default `220 ms`) to editable preset levels (`64, 128, 192, 255` = `25% / 50% / 75% / 100%`).
  - **Top-Priority Brake Rule**: Pressing brake (`LT > TriggerThreshold` or bound brake key) always cancels cruise control and resets throttle to `0` unconditionally.
  - **Focus-Loss Failsafe**: `WM_KILLFOCUS` and inactive `WM_ACTIVATE` immediately disengage cruise control and zero throttle.
  - **Emergency Disengage / Kill-Switch**: Hotkey (default `Esc`) and menu button for instant reset.
  - **Delta-Time Clamping**: Clamps `delta_t <= 0.05s` (50 ms) to avoid sudden surges after frame spikes or pauses.
- **Render Hook Fault Tolerance (DX12)**:
  - Hooks DirectX 12 `IDXGISwapChain` via the Dummy Device pattern with the official Dear ImGui DirectX 12 backend.
  - If DXGI hooking fails or encounters an incompatible SwapChain/overlay, the plugin logs `WARN: Render hook bypassed. Input processing active.` and continues throttle emulation uninterrupted.
- **Hidden Mode (`InterceptControl` switch)**:
  - Set `InterceptControl=false` in `SmoothGas.ini` (or uncheck **Intercept Control** in the trainer menu) to hide the script's presence: raw trigger/keyboard input passes through untouched (no control interception) and the HUD overlay is hidden.
  - In hidden mode the script is fully inert: no tap gestures (double/triple-tap cruise), no brake/kill-switch hotkeys, no focus-loss resets, and no button interception at all. The **only** processed key is the menu toggle key.
  - The trainer menu still opens/closes with the configured toggle key, so you can re-enable interception from the menu or re-edit `SmoothGas.ini`.
  - Disabling the switch immediately resets throttle to `0` so a previously held cruise value is never resumed.
- **Localized Trainer Menu (English / Русский)**:
  - The whole trainer menu UI is localized through an internal translation layer. Switch the language with the **Language** main-screen item (`English` / `Русский`); the choice applies immediately and persists in `SmoothGas.ini` (`[Menu] Language=en|ru`, built-in default `en`; bundled template `ru`).
  - Russian text needs a Cyrillic-capable font: SmoothGas loads `SmoothGasFont.ttf` from next to `SmoothGas.asi` if present, otherwise falls back to the Windows system Arial. ImGui 1.91.8 draws every glyph with one font and has no cross-font fallback, so the loaded font becomes the primary font for the whole menu in both languages; if no Cyrillic font is found the embedded Latin-only default (ProggyClean) is used and Russian shows missing glyphs.
- **4 Customizable HUD Overlay Skins**:
  - `Linear Bar` (rounded bar with white preset tick markers at 40% opacity)
  - `Dial Gauge` (270 deg sweep, `135°` to `405°`, trigonometric needle)
  - `Rally Arc` (24 independent segments with `2°` gaps, `1.5 Hz` pulse in `LOCK`)
  - `Minimal Badge` (compact translucent value + English status badge)
  - Drag-and-drop repositioning while the trainer menu is open (auto-saves position to `SmoothGas.ini`).

## Installation (Pre-built GitHub Release)

The easiest way to use SmoothGas is to download a pre-built release package (built automatically via GitHub Actions on Windows x64):

1. Open the repository's **Releases** page on GitHub and download the latest `SmoothGas-<version>-win-x64.zip` archive.
2. Extract the archive. It contains:
   - `SmoothGas.asi` — the compiled plugin binary
   - `SmoothGas.ini` — default configuration file (optional)
   - `README.md` and `LICENSE`
3. Copy `SmoothGas.asi` into your GTA VI VODKA launcher `mods/` directory.
4. *(Optional)* Copy `SmoothGas.ini` into the same `mods/` directory. If omitted, SmoothGas auto-generates a default `SmoothGas.ini` on first launch.
5. Launch the game and press **`F8`** to open the in-game trainer menu. Check `SmoothGas.log` in the `mods/` directory for startup diagnostics.

## Build From Source (Windows x64)

### Requirements

- **OS**: Windows 11 / Windows 10 (x64)
- **Toolchain**: Visual Studio 2022 (`MSVC v143` toolset, Desktop development with C++)
- **CMake**: 3.24 or newer
- **Runtime**: Statically linked CRT (`/MT` Release, `/MTd` Debug) — no extra VC++ redistributable required

### Build Steps

From a **Developer PowerShell for VS 2022** or standard terminal in the repository root:

```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The compiled plugin is written to:

```text
build/Release/SmoothGas.asi
```

Copy `build/Release/SmoothGas.asi` (and optionally `config/SmoothGas.ini`) into your VODKA launcher `mods/` directory.

## Default Controls & Hotkeys

| Action | Default Binding | Notes |
| :--- | :--- | :--- |
| Toggle Trainer Menu | `U` (`0x75`) bundled / `F8` (`0x77`) built-in | Configurable `F1`–`F12` or any key in menu / `SmoothGas.ini` |
| Primary Throttle | `W` (`0x57`) / Gamepad `RT` | Editable via Key-Picker |
| Secondary Throttle | `Up Arrow` (`0x26`) | Optional (`0x00` disables) |
| Brake / Cancel | `S` (`0x53`) / Gamepad `LT` | Always cancels active cruise and zeroes throttle |
| Emergency Disengage | `Esc` (`0x1B`) | Kill-switch hotkey (`0x00` disables); while the menu is open, `Esc` navigates back instead |
| Double-Tap Throttle | `<= 280 ms` | Engages `LOCK` (current throttle cruise) |
| Triple-Tap Throttle | `+<= 220 ms` | Upgrades to `PRESET [N]` cruise levels |

## Trainer Menu — Keyboard & Gamepad Navigation (TV / couch friendly)

The trainer menu is fully operable without a mouse. Keyboard and gamepad share
one navigation code path with debounced hold-to-repeat (one press = one action;
holding scrolls/adjusts continuously at a rate-limited interval).

| Action | Keyboard | Gamepad (XInput) |
| :--- | :--- | :--- |
| Move selection | `Up` / `Down` arrows | D-pad Up/Down or left stick Y |
| Activate / open / toggle | `Enter` or `Space` | `A` button |
| Adjust slider / cycle value | `Left` / `Right` arrows | D-pad Left/Right, left stick X, or `LB` / `RB` |
| Back / close menu | `Esc` | `B` button |

- **Main screen**: large list of top-level items on the **right** side of the screen; the focused item gets a brighter fill, thick border, and a taller row so it reads from across a room. A description hint line below the list explains the selected item.
- **Edit screens**: selecting an item opens a bigger panel for that setting; `Esc` / `B` returns to the Main screen, `Esc` / `B` on the Main screen closes the menu.
- **Key bindings**: activating a binding row starts Key-Picker capture ("Press any key…"); `Esc` cancels the capture.
- **Font scale**: `[Menu] MenuFontScale` (default `1.4`) scales all menu fonts for TV readability; `NavInitialDelayMs` (default `350`) and `NavRepeatRateMs` (default `90`) tune hold-to-repeat timing.
- **Language**: the **Language** main-screen item switches the whole UI between English and Русский; the choice applies immediately and is saved with **Save Config (SmoothGas.ini)** (`[Menu] Language=en|ru`, built-in default `en`; bundled template `ru`). Navigation works identically in both languages.
- **Cyrillic font**: Russian menu text requires a Cyrillic-capable TTF. SmoothGas probes `SmoothGasFont.ttf` next to `SmoothGas.asi`, then the Windows system Arial (present on every Windows install) and loads the first one found as the primary menu font with a Latin+Cyrillic glyph range. ImGui 1.91.8 cannot mix fonts per glyph, so the whole menu (both languages) renders with that font; if none is found the embedded Latin-only default (ProggyClean) is used and Russian text shows missing glyphs. `SmoothGas.log` records which font was loaded.
- The mouse still works everywhere (clicking rows, dragging sliders, dragging the HUD overlay); navigation is additive, not a replacement.
- While the menu is open, all game input is isolated so navigation input never leaks into gameplay — see **Input Isolation While the Menu Is Open** below.

## Input Isolation While the Menu Is Open

While the trainer menu is open, the game sees neutral input and every input
event is delivered to the trainer UI instead:

- **Keyboard**: `WM_KEYDOWN` / `WM_SYSKEYDOWN` / `WM_CHAR` / `WM_UNICHAR`
  messages are swallowed by the WndProc subclass, and `GetAsyncKeyState` /
  `GetKeyState` / `GetRawInputData` are hooked (MinHook on `user32.dll`) to
  report zeroed state to the game, so even polling-style key checks cannot
  leak. Key-up messages still pass through so the game's internal key state
  returns to neutral (a release without a press is inert).
- **Gamepad**: `XInputGetState` / `XInputGetStateEx` and GameInput
  `GetGamepadState` readings deliver zeroed buttons, triggers, and sticks
  while the menu is open; throttle processing is skipped then.
- **Mouse**: mouse move / click / wheel and `WM_INPUT` messages are blocked
  while the menu is open (ImGui still receives them for menu interaction and
  HUD overlay drag-and-drop).
- **The menu stays fully operable**: the mod's own sampling reads the real,
  unhooked state (`SmoothGas::InputHook::ReadRealGetAsyncKeyState`,
  `ReadRealXInputGetState`) and trusted-scope guards protect the ImGui Win32
  backend's key-state sampling, so isolation never blinds the menu itself.
  The toggle key (`F8`) and the emergency disengage hotkey keep working while
  the menu is open.
- Closing the menu restores full game input immediately; `SmoothGas.log`
  records one INFO line per menu session when each isolation layer engages.

## Repository Structure

```text
SmoothGas/
├── CMakeLists.txt
├── README.md
├── .gitignore
├── config/
│   └── SmoothGas.ini
├── third_party/
│   ├── minhook/              # MinHook v1.3.3 (x64 HDE64)
│   ├── imgui/                # Dear ImGui v1.91.8 (Win32 + DX12 backend)
│   └── simpleini/            # SimpleIni v4.28 header-only
└── src/
    ├── dllmain.cpp           # Safe DllMain, worker thread, logging, lifecycle
    ├── config.{h,cpp}        # Thread-safe SimpleIni config manager
    ├── gas_logic.{h,cpp}     # Throttle state machine & tap gestures
    ├── input_hook.{h,cpp}    # GameInput reading hooks with XInput fallback + menu input isolation
    ├── render_hook.{h,cpp}   # Fail-safe DX12 IDXGISwapChain hook & ImGui host
    ├── trainer_menu.{h,cpp}  # Localized (EN/RU) ImGui trainer menu & WndProc isolation
    ├── i18n.{h,cpp}          # Trainer-menu translation tables (English/Russian)
    └── overlay_skins.{h,cpp} # 4 HUD indicator skins + drag-and-drop
```

## Configuration

All settings are stored in `SmoothGas.ini` next to `SmoothGas.asi` across six sections:

- `[General]` — mode, input source, primary/secondary gas keys, brake key, trigger threshold
- `[Speed]` — ramp up, coast fall, release drop speeds, max gas clamp
- `[TapGestures]` — double/triple-tap toggles, time windows, debounce, preset levels, behavior
- `[Overlay]` — visibility, skin (`0..3`), position `(X, Y)`, scale, alpha, units (`RAW` / `%`)
- `[Hotkeys]` — menu toggle key (`F1`–`F12`), emergency disengage kill-switch key
- `[Menu]` — `MenuFontScale` (menu font scale for TV readability), `NavInitialDelayMs` / `NavRepeatRateMs` (keyboard/gamepad hold-to-repeat timing), `Language` (`en` / `ru` — trainer menu UI language, built-in default `en`; bundled template `ru`)

Changes made in the in-game trainer menu take effect immediately and can be saved via **Save Config (SmoothGas.ini)**. Dragging the HUD overlay while the menu is open automatically saves the updated position on release.

The repository ships a ready-made default configuration at `config/SmoothGas.ini`, which the release workflow packages into the download zip as `SmoothGas.ini`. It is serialized in the mod's own SimpleIni format (each comment on its own line, spaces around `=`) and currently carries these defaults: `Language=ru`, `ToggleMenuKey=0x75` (`U`), `Skin=0` (Linear Bar) at position `(30, 670)`, `Scale=1.25`, `Alpha=0.45`, and `Units=1` (percentage). When no `SmoothGas.ini` exists next to `SmoothGas.asi`, the mod instead auto-generates one from its built-in defaults (`en`, `F8`, Dial Gauge, RAW units, position `120/820`, scale `1.0`, alpha `0.85`).

To refresh the bundled default after tuning settings in-game, copy the mod-generated `SmoothGas.ini` (written next to `SmoothGas.asi`) back into `config/SmoothGas.ini`. SimpleIni parses both the compact hand-written and the generated format identically, so either is a valid default.

## License & Third-Party Notices

- **SmoothGas** — MIT License (see `LICENSE`).
- **MinHook v1.3.3** — see `third_party/minhook/LICENSE.txt`.
- **Dear ImGui v1.91.8** — see `third_party/imgui/LICENSE.txt`.
- **SimpleIni v4.28** — MIT License (header notice in `third_party/simpleini/SimpleIni.h`).
