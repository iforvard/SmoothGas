#pragma once

#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Forward-declared ImGui type (render_hook.h stays ImGui-header-free).
// Declared at global scope so it names ImGui's ::ImFont, not a namespace-local
// distinct type.
struct ImFont;

namespace SmoothGas::RenderHook {

using LogCallback =
    std::function<void(const char *level, const std::string &message)>;
using RenderCallback = std::function<void()>;
using WindowReadyCallback = std::function<void(HWND gameWindow)>;

// Initializes the DX12-only IDXGISwapChain / ID3D12CommandQueue render hook
// using the Dummy Device pattern and MinHook on Present (vtable index 8),
// Present1 (vtable index 22), ResizeBuffers (vtable index 13), and
// ExecuteCommandLists (vtable index 10).
//
// Fail-safe guarantee: if initialization fails for any reason, the hook enters
// bypassed mode, logs "WARN: Render hook bypassed. Input processing active.",
// and returns false without interrupting game execution or throttle processing.
//
// Zero memory offsets: strictly uses COM vtable indices and documented APIs.
bool Initialize(LogCallback logger = nullptr);

// Disables hooks and releases ImGui/DX12 resources cleanly.
void Shutdown();

// Registers the callback executed once per frame between ImGui::NewFrame()
// and ImGui::Render().
void SetRenderCallback(RenderCallback callback);

// Registers the callback invoked once the game HWND is captured and ImGui Win32
// backend is initialized.
void SetWindowReadyCallback(WindowReadyCallback callback);

bool IsInitialized() noexcept;
bool IsImGuiReady() noexcept;
bool IsBypassed() noexcept;
HWND GetGameWindow() noexcept;

// Returns the large help-panel font (Latin+Cyrillic, ~1.5x the menu font
// size), loaded together with the menu font in LoadMenuFonts. Used via
// ImGui::PushFont inside the trainer-menu help panel only; the global menu
// font is unchanged. Returns nullptr when no Latin+Cyrillic TTF was
// available (the panel then falls back to the default menu font).
ImFont* GetMenuHelpFont() noexcept;

} // namespace SmoothGas::RenderHook
