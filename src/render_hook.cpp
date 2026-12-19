#include "render_hook.h"

#include <d3d11.h>
#include <dxgi.h>

#include <atomic>
#include <exception>
#include <mutex>
#include <string>
#include <utility>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

namespace SmoothGas::RenderHook {
namespace {

constexpr std::size_t kSwapChainPresentIndex = 8;
constexpr std::size_t kSwapChainResizeBuffersIndex = 13;
constexpr const wchar_t* kDummyWindowClassName = L"SmoothGasDummyWindowClass";
constexpr const char* kBypassWarningMessage =
    "Render hook bypassed. Input processing active.";

using FnPresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwapChain, UINT syncInterval, UINT flags);
using FnResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain* pSwapChain,
    UINT bufferCount,
    UINT width,
    UINT height,
    DXGI_FORMAT newFormat,
    UINT swapChainFlags
);

std::mutex g_callbackMutex;
std::mutex g_renderMutex;

LogCallback g_logger;
RenderCallback g_renderCallback;
WindowReadyCallback g_windowReadyCallback;

void* g_targetPresent = nullptr;
void* g_targetResizeBuffers = nullptr;
FnPresent g_origPresent = nullptr;
FnResizeBuffers g_origResizeBuffers = nullptr;
bool g_presentHooked = false;
bool g_resizeBuffersHooked = false;
bool g_minHookInitializedByUs = false;

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
ID3D11RenderTargetView* g_renderTargetView = nullptr;
std::atomic<HWND> g_gameWindow{nullptr};

std::atomic<bool> g_initialized{false};
std::atomic<bool> g_imguiReady{false};
std::atomic<bool> g_bypassed{false};
std::atomic<bool> g_shuttingDown{false};

void LogMsg(const char* level, const std::string& message) {
    LogCallback cb;
    {
        std::lock_guard<std::mutex> lock(g_callbackMutex);
        cb = g_logger;
    }
    if (cb) {
        cb(level, message);
    }
}

void LogBypassWarning(const std::string& reason) {
    if (!reason.empty()) {
        LogMsg("WARN", reason);
    }
    LogMsg("WARN", kBypassWarningMessage);
}

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

void ReleaseRenderTargetLocked() noexcept {
    SafeRelease(g_renderTargetView);
}

bool CreateRenderTargetLocked(IDXGISwapChain* pSwapChain) noexcept {
    if (pSwapChain == nullptr || g_device == nullptr) {
        return false;
    }

    ReleaseRenderTargetLocked();

    ID3D11Texture2D* backBuffer = nullptr;
    const HRESULT getBufHr = pSwapChain->GetBuffer(
        0,
        __uuidof(ID3D11Texture2D),
        reinterpret_cast<void**>(&backBuffer)
    );
    if (FAILED(getBufHr) || backBuffer == nullptr) {
        return false;
    }

    const HRESULT rtvHr = g_device->CreateRenderTargetView(backBuffer, nullptr, &g_renderTargetView);
    backBuffer->Release();
    return SUCCEEDED(rtvHr) && g_renderTargetView != nullptr;
}

void CleanupImGuiAndDeviceLocked() noexcept {
    if (g_imguiReady.exchange(false, std::memory_order_acq_rel)) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui::DestroyContext();
        }
    }
    ReleaseRenderTargetLocked();
    SafeRelease(g_context);
    SafeRelease(g_device);
    g_gameWindow.store(nullptr, std::memory_order_release);
}

// Plain SEH-isolated helper (no C++ objects with destructors) to probe
// IDXGISwapChain vtable pointers safely even under aggressive third-party overlays.
bool QueryDummySwapChainVtable(void** outPresent, void** outResizeBuffers, HRESULT* outHr) noexcept {
    if (outPresent == nullptr || outResizeBuffers == nullptr || outHr == nullptr) {
        return false;
    }
    *outPresent = nullptr;
    *outResizeBuffers = nullptr;
    *outHr = E_FAIL;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kDummyWindowClassName;

    const ATOM classAtom = RegisterClassExW(&wc);
    const bool registeredByUs = (classAtom != 0);
    if (!registeredByUs && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    HWND dummyHwnd = CreateWindowExW(
        0,
        kDummyWindowClassName,
        L"SmoothGas Dummy",
        WS_OVERLAPPEDWINDOW,
        0,
        0,
        100,
        100,
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr
    );
    if (dummyHwnd == nullptr) {
        if (registeredByUs) {
            UnregisterClassW(kDummyWindowClassName, wc.hInstance);
        }
        return false;
    }

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 1;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferDesc.Width = 2;
    scd.BufferDesc.Height = 2;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = dummyHwnd;
    scd.SampleDesc.Count = 1;
    scd.SampleDesc.Quality = 0;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL featureLevels[2] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1
    };

    IDXGISwapChain* dummySwapChain = nullptr;
    ID3D11Device* dummyDevice = nullptr;
    ID3D11DeviceContext* dummyContext = nullptr;
    D3D_FEATURE_LEVEL achievedLevel = D3D_FEATURE_LEVEL_11_0;
    bool ok = false;

#ifdef _MSC_VER
    __try {
#endif
        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            0,
            featureLevels,
            2,
            D3D11_SDK_VERSION,
            &scd,
            &dummySwapChain,
            &dummyDevice,
            &achievedLevel,
            &dummyContext
        );

        // Fallback to WARP software adapter if hardware dummy device creation fails.
        if (FAILED(hr)) {
            hr = D3D11CreateDeviceAndSwapChain(
                nullptr,
                D3D_DRIVER_TYPE_WARP,
                nullptr,
                0,
                featureLevels,
                2,
                D3D11_SDK_VERSION,
                &scd,
                &dummySwapChain,
                &dummyDevice,
                &achievedLevel,
                &dummyContext
            );
        }

        *outHr = hr;
        if (SUCCEEDED(hr) && dummySwapChain != nullptr) {
            void** vtable = *reinterpret_cast<void***>(dummySwapChain);
            if (vtable != nullptr) {
                *outPresent = vtable[kSwapChainPresentIndex];
                *outResizeBuffers = vtable[kSwapChainResizeBuffersIndex];
                ok = (*outPresent != nullptr && *outResizeBuffers != nullptr);
            }
        }
#ifdef _MSC_VER
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outHr = E_UNEXPECTED;
        ok = false;
    }
#endif

    SafeRelease(dummySwapChain);
    SafeRelease(dummyContext);
    SafeRelease(dummyDevice);
    DestroyWindow(dummyHwnd);
    if (registeredByUs) {
        UnregisterClassW(kDummyWindowClassName, wc.hInstance);
    }

    return ok;
}

bool InitImGuiForSwapChainLocked(IDXGISwapChain* pSwapChain, HWND* outWindow) {
    if (pSwapChain == nullptr) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(pSwapChain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
        LogBypassWarning("Failed to retrieve IDXGISwapChain output window.");
        return false;
    }

    ID3D11Device* device = nullptr;
    if (FAILED(pSwapChain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) ||
        device == nullptr) {
        // E.g. host process is running DirectX 12 (reserved for Phase 2).
        LogBypassWarning("SwapChain does not expose an ID3D11Device (DX11 MVP required).");
        return false;
    }

    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    if (context == nullptr) {
        device->Release();
        LogBypassWarning("Failed to retrieve ID3D11DeviceContext.");
        return false;
    }

    g_device = device;
    g_context = context;
    g_gameWindow.store(desc.OutputWindow, std::memory_order_release);

    if (!CreateRenderTargetLocked(pSwapChain)) {
        CleanupImGuiAndDeviceLocked();
        LogBypassWarning("Failed to create DX11 render target view for overlay.");
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // Do not generate an extra imgui.ini file in the game directory.
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplWin32_Init(desc.OutputWindow)) {
        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui::DestroyContext();
        }
        ReleaseRenderTargetLocked();
        SafeRelease(g_context);
        SafeRelease(g_device);
        g_gameWindow.store(nullptr, std::memory_order_release);
        LogBypassWarning("ImGui_ImplWin32_Init failed.");
        return false;
    }

    if (!ImGui_ImplDX11_Init(g_device, g_context)) {
        ImGui_ImplWin32_Shutdown();
        if (ImGui::GetCurrentContext() != nullptr) {
            ImGui::DestroyContext();
        }
        ReleaseRenderTargetLocked();
        SafeRelease(g_context);
        SafeRelease(g_device);
        g_gameWindow.store(nullptr, std::memory_order_release);
        LogBypassWarning("ImGui_ImplDX11_Init failed.");
        return false;
    }

    g_imguiReady.store(true, std::memory_order_release);
    if (outWindow != nullptr) {
        *outWindow = desc.OutputWindow;
    }
    LogMsg("INFO", "Dear ImGui initialized with Win32 and DirectX 11 backends.");
    return true;
}

void RemoveInstalledHooks() noexcept {
    if (g_presentHooked && g_targetPresent != nullptr) {
        MH_DisableHook(g_targetPresent);
        MH_RemoveHook(g_targetPresent);
        g_presentHooked = false;
        g_targetPresent = nullptr;
        g_origPresent = nullptr;
    }
    if (g_resizeBuffersHooked && g_targetResizeBuffers != nullptr) {
        MH_DisableHook(g_targetResizeBuffers);
        MH_RemoveHook(g_targetResizeBuffers);
        g_resizeBuffersHooked = false;
        g_targetResizeBuffers = nullptr;
        g_origResizeBuffers = nullptr;
    }
    if (g_minHookInitializedByUs) {
        MH_Uninitialize();
        g_minHookInitializedByUs = false;
    }
}

void RenderImGuiFrame(IDXGISwapChain* pSwapChain) {
    HWND newlyReadyWindow = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (g_shuttingDown.load(std::memory_order_acquire) ||
            g_bypassed.load(std::memory_order_acquire)) {
            return;
        }

        if (!g_imguiReady.load(std::memory_order_acquire)) {
            if (!InitImGuiForSwapChainLocked(pSwapChain, &newlyReadyWindow)) {
                g_bypassed.store(true, std::memory_order_release);
                return;
            }
        } else if (g_renderTargetView == nullptr) {
            if (!CreateRenderTargetLocked(pSwapChain)) {
                return;
            }
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        RenderCallback renderCb;
        {
            std::lock_guard<std::mutex> cbLock(g_callbackMutex);
            renderCb = g_renderCallback;
        }
        if (renderCb) {
            renderCb();
        }

        ImGui::Render();
        ID3D11RenderTargetView* prevRtv = nullptr;
        ID3D11DepthStencilView* prevDsv = nullptr;
        g_context->OMGetRenderTargets(1, &prevRtv, &prevDsv);
        g_context->OMSetRenderTargets(1, &g_renderTargetView, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_context->OMSetRenderTargets(1, &prevRtv, prevDsv);
        SafeRelease(prevRtv);
        SafeRelease(prevDsv);
    }

    // Invoke WindowReady callback outside g_renderMutex to prevent lock ordering issues.
    if (newlyReadyWindow != nullptr) {
        WindowReadyCallback readyCb;
        {
            std::lock_guard<std::mutex> cbLock(g_callbackMutex);
            readyCb = g_windowReadyCallback;
        }
        if (readyCb) {
            readyCb(newlyReadyWindow);
        }
    }
}

HRESULT STDMETHODCALLTYPE DetourPresent(IDXGISwapChain* pSwapChain, UINT syncInterval, UINT flags) {
    const FnPresent orig = g_origPresent;
    if (orig == nullptr) {
        return E_FAIL;
    }

    if (!g_bypassed.load(std::memory_order_acquire) &&
        !g_shuttingDown.load(std::memory_order_acquire)) {
        try {
            RenderImGuiFrame(pSwapChain);
        } catch (const std::exception& ex) {
            g_bypassed.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(g_renderMutex);
                CleanupImGuiAndDeviceLocked();
            }
            LogBypassWarning(std::string("Exception during render frame: ") + ex.what());
        } catch (...) {
            g_bypassed.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(g_renderMutex);
                CleanupImGuiAndDeviceLocked();
            }
            LogBypassWarning("Unknown exception during render frame.");
        }
    }

    return orig(pSwapChain, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE DetourResizeBuffers(
    IDXGISwapChain* pSwapChain,
    UINT bufferCount,
    UINT width,
    UINT height,
    DXGI_FORMAT newFormat,
    UINT swapChainFlags
) {
    const FnResizeBuffers orig = g_origResizeBuffers;
    if (orig == nullptr) {
        return E_FAIL;
    }

    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        ReleaseRenderTargetLocked();
    }

    const HRESULT hr = orig(pSwapChain, bufferCount, width, height, newFormat, swapChainFlags);

    if (SUCCEEDED(hr) &&
        g_imguiReady.load(std::memory_order_acquire) &&
        !g_bypassed.load(std::memory_order_acquire) &&
        !g_shuttingDown.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        CreateRenderTargetLocked(pSwapChain);
    }

    return hr;
}

}  // namespace

bool Initialize(LogCallback logger) {
    {
        std::lock_guard<std::mutex> lock(g_callbackMutex);
        g_logger = std::move(logger);
    }

    if (g_initialized.load(std::memory_order_acquire)) {
        return !g_bypassed.load(std::memory_order_acquire);
    }

    g_shuttingDown.store(false, std::memory_order_release);
    g_bypassed.store(false, std::memory_order_release);

    try {
        void* presentAddr = nullptr;
        void* resizeBuffersAddr = nullptr;
        HRESULT probeHr = E_FAIL;
        if (!QueryDummySwapChainVtable(&presentAddr, &resizeBuffersAddr, &probeHr)) {
            g_bypassed.store(true, std::memory_order_release);
            g_initialized.store(true, std::memory_order_release);
            LogBypassWarning("DX11 dummy SwapChain probe failed (HRESULT=" +
                             std::to_string(static_cast<long>(probeHr)) + ").");
            return false;
        }

        const MH_STATUS mhStatus = MH_Initialize();
        if (mhStatus == MH_OK) {
            g_minHookInitializedByUs = true;
        } else if (mhStatus == MH_ERROR_ALREADY_INITIALIZED) {
            g_minHookInitializedByUs = false;
        } else {
            g_bypassed.store(true, std::memory_order_release);
            g_initialized.store(true, std::memory_order_release);
            LogBypassWarning("MH_Initialize failed for render hook (status=" +
                             std::to_string(static_cast<int>(mhStatus)) + ").");
            return false;
        }

        const MH_STATUS createPresent = MH_CreateHook(
            presentAddr,
            reinterpret_cast<void*>(&DetourPresent),
            reinterpret_cast<void**>(&g_origPresent)
        );
        if (createPresent != MH_OK) {
            RemoveInstalledHooks();
            g_bypassed.store(true, std::memory_order_release);
            g_initialized.store(true, std::memory_order_release);
            LogBypassWarning("MH_CreateHook failed for IDXGISwapChain::Present (status=" +
                             std::to_string(static_cast<int>(createPresent)) + ").");
            return false;
        }
        g_targetPresent = presentAddr;
        g_presentHooked = true;

        const MH_STATUS createResize = MH_CreateHook(
            resizeBuffersAddr,
            reinterpret_cast<void*>(&DetourResizeBuffers),
            reinterpret_cast<void**>(&g_origResizeBuffers)
        );
        if (createResize != MH_OK) {
            RemoveInstalledHooks();
            g_bypassed.store(true, std::memory_order_release);
            g_initialized.store(true, std::memory_order_release);
            LogBypassWarning("MH_CreateHook failed for IDXGISwapChain::ResizeBuffers (status=" +
                             std::to_string(static_cast<int>(createResize)) + ").");
            return false;
        }
        g_targetResizeBuffers = resizeBuffersAddr;
        g_resizeBuffersHooked = true;

        const MH_STATUS enablePresent = MH_EnableHook(g_targetPresent);
        const MH_STATUS enableResize = MH_EnableHook(g_targetResizeBuffers);
        if (enablePresent != MH_OK || enableResize != MH_OK) {
            RemoveInstalledHooks();
            g_bypassed.store(true, std::memory_order_release);
            g_initialized.store(true, std::memory_order_release);
            LogBypassWarning("MH_EnableHook failed for DXGI SwapChain hooks.");
            return false;
        }

        g_initialized.store(true, std::memory_order_release);
        LogMsg("INFO", "DX11 render hook installed (Present #8, ResizeBuffers #13).");
        return true;
    } catch (const std::exception& ex) {
        RemoveInstalledHooks();
        g_bypassed.store(true, std::memory_order_release);
        g_initialized.store(true, std::memory_order_release);
        LogBypassWarning(std::string("Exception during render hook initialization: ") + ex.what());
        return false;
    } catch (...) {
        RemoveInstalledHooks();
        g_bypassed.store(true, std::memory_order_release);
        g_initialized.store(true, std::memory_order_release);
        LogBypassWarning("Unknown exception during render hook initialization.");
        return false;
    }
}

void Shutdown() {
    g_shuttingDown.store(true, std::memory_order_release);

    if (!g_initialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    // Remove hooks first so no new frames enter DetourPresent/DetourResizeBuffers.
    RemoveInstalledHooks();

    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        CleanupImGuiAndDeviceLocked();
    }

    g_bypassed.store(false, std::memory_order_release);
    LogMsg("INFO", "DX11 render hook shut down cleanly.");
}

void SetRenderCallback(RenderCallback callback) {
    std::lock_guard<std::mutex> lock(g_callbackMutex);
    g_renderCallback = std::move(callback);
}

void SetWindowReadyCallback(WindowReadyCallback callback) {
    std::lock_guard<std::mutex> lock(g_callbackMutex);
    g_windowReadyCallback = std::move(callback);
}

bool IsInitialized() noexcept {
    return g_initialized.load(std::memory_order_acquire);
}

bool IsImGuiReady() noexcept {
    return g_imguiReady.load(std::memory_order_acquire);
}

bool IsBypassed() noexcept {
    return g_bypassed.load(std::memory_order_acquire);
}

HWND GetGameWindow() noexcept {
    return g_gameWindow.load(std::memory_order_acquire);
}

}  // namespace SmoothGas::RenderHook
