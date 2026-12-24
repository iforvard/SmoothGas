#pragma once

#include <cstdint>
#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace SmoothGas::TrainerMenu {

using LogCallback = std::function<void(const char* level, const std::string& message)>;

// Initializes trainer menu state and logger. Call before AttachWindow().
void Initialize(LogCallback logger = nullptr);

// Subclasses the game window via SetWindowLongPtrW(..., GWLP_WNDPROC, ...)
// to handle ToggleMenuKey (F1-F12), EmergencyDisengageKey, WM_KILLFOCUS /
// inactive WM_ACTIVATE failsafe resets, and input isolation while open.
bool AttachWindow(HWND gameWindow);

// Restores the original game WndProc and closes the trainer menu cleanly.
// Must be called BEFORE RenderHook::Shutdown() so ImGui teardown is safe.
void Shutdown();

// Renders the Dear ImGui trainer menu when open. All menu text is localized
// through the SmoothGas::I18n layer (English/Russian, persisted in
// SmoothGas.ini [Menu] Language).
// Fully keyboard/gamepad-navigable (arrow keys / D-pad, Enter/A, Esc/B,
// LB/RB for values) with a Main -> Edit screen state machine and a
// description hint line. Intended to be called once per frame between
// ImGui::NewFrame() and ImGui::Render().
void Render();

bool IsMenuOpen() noexcept;
void SetMenuOpen(bool open) noexcept;

// Returns a human-readable name for a Windows virtual-key code. Intentionally
// language-neutral (key names and hex codes stay identical in both languages).
std::string FormatVirtualKeyName(uint32_t vk);

}  // namespace SmoothGas::TrainerMenu
