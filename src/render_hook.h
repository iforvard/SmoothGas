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

namespace SmoothGas::RenderHook {

using LogCallback = std::function<void(const char* level, const std::string& message)>;
using RenderCallback = std::function<void()>;
using WindowReadyCallback = std::function<void(HWND gameWindow)>;

// Initializes the DX11 IDXGISwapChain render hook (MVP backend) using the
// Dummy Device pattern and MinHook on Present (vtable index 8) and
// ResizeBuffers (vtable index 13).
//
// Fail-safe guarantee: if initialization fails for any reason, the hook enters
// bypassed mode, logs "WARN: Render hook bypassed. Input processing active.",
// and returns false without interrupting game execution or throttle processing.
//
// Zero memory offsets: strictly uses COM vtable indices and documented DX11/DXGI APIs.
bool Initialize(LogCallback logger = nullptr);

// Disables DXGI hooks and releases ImGui/DX11 resources cleanly.
void Shutdown();

// Registers the callback executed once per frame between ImGui::NewFrame()
// and ImGui::Render() (used by trainer menu in Step 4 and HUD skins in Step 5).
void SetRenderCallback(RenderCallback callback);

// Registers the callback invoked once the game HWND is captured and ImGui Win32
// backend is initialized (used by WndProc subclassing in Step 4).
void SetWindowReadyCallback(WindowReadyCallback callback);

bool IsInitialized() noexcept;
bool IsImGuiReady() noexcept;
bool IsBypassed() noexcept;
HWND GetGameWindow() noexcept;

}  // namespace SmoothGas::RenderHook
