#include "render_hook.h"

#include <d3d12.h>
#include <dxgi1_4.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"
#include "input_hook.h"

namespace SmoothGas::RenderHook {
namespace {

constexpr std::size_t kSwapChainPresentIndex = 8;
constexpr std::size_t kSwapChainPresent1Index = 22;
constexpr std::size_t kSwapChainResizeBuffersIndex = 13;
constexpr std::size_t kCommandQueueExecuteCommandListsIndex = 10;
constexpr UINT kMaxSrvDescriptorCount = 64;

constexpr const wchar_t *kDummyWindowClassName = L"SmoothGasDummyWindowClass";
constexpr const char *kBypassWarningMessage =
    "Render hook bypassed. Input processing active.";

using FnPresent = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *pSwapChain,
                                               UINT syncInterval, UINT flags);
using FnPresent1 = HRESULT(STDMETHODCALLTYPE *)(
    IDXGISwapChain1 *pSwapChain, UINT syncInterval, UINT flags,
    const DXGI_PRESENT_PARAMETERS *pPresentParameters);
using FnResizeBuffers = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *pSwapChain,
                                                     UINT bufferCount,
                                                     UINT width, UINT height,
                                                     DXGI_FORMAT newFormat,
                                                     UINT swapChainFlags);
using FnExecuteCommandLists = void(STDMETHODCALLTYPE *)(
    ID3D12CommandQueue *pCommandQueue, UINT numCommandLists,
    ID3D12CommandList *const *ppCommandLists);

struct Dx12FrameContext {
  ID3D12CommandAllocator *allocator = nullptr;
  ID3D12Resource *renderTarget = nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle{};
  UINT64 fenceValue = 0;
};

std::mutex g_callbackMutex;
std::mutex g_renderMutex;
std::mutex g_resizeMutex;

LogCallback g_logger;
RenderCallback g_renderCallback;
WindowReadyCallback g_windowReadyCallback;

void *g_targetPresent = nullptr;
void *g_targetPresent1 = nullptr;
void *g_targetResizeBuffers = nullptr;
void *g_targetExecuteCommandLists = nullptr;

FnPresent g_origPresent = nullptr;
FnPresent1 g_origPresent1 = nullptr;
FnResizeBuffers g_origResizeBuffers = nullptr;
FnExecuteCommandLists g_origExecuteCommandLists = nullptr;

bool g_presentHooked = false;
bool g_present1Hooked = false;
bool g_resizeBuffersHooked = false;
bool g_executeCommandListsHooked = false;
bool g_minHookInitializedByUs = false;

std::atomic<HWND> g_gameWindow{nullptr};

// Large help-panel font handle (nullptr when no Latin+Cyrillic TTF is
// available). Lives with the ImGui font atlas; cleared on context teardown.
ImFont* g_menuHelpFont = nullptr;

// DX12 state
ID3D12Device *g_d3d12Device = nullptr;
ID3D12CommandQueue *g_d3d12CommandQueue = nullptr;
ID3D12DescriptorHeap *g_d3d12RtvHeap = nullptr;
ID3D12DescriptorHeap *g_d3d12SrvHeap = nullptr;
ID3D12GraphicsCommandList *g_d3d12CmdList = nullptr;
ID3D12Fence *g_d3d12Fence = nullptr;
HANDLE g_d3d12FenceEvent = nullptr;
UINT64 g_d3d12NextFenceValue = 0;
UINT g_d3d12RtvDescriptorSize = 0;
UINT g_d3d12BufferCount = 0;
DXGI_FORMAT g_d3d12BackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
std::vector<Dx12FrameContext> g_d3d12Frames;
std::vector<bool> g_d3d12SrvFreeIndices;
UINT g_d3d12SrvNextSearch = 0;

std::atomic<bool> g_loggedCapturedQueue{false};
std::atomic<bool> g_loggedRejectedQueue{false};
std::atomic<bool> g_loggedFirstDx12Present{false};
std::atomic<bool> g_loggedFirstDx12Present1{false};
std::atomic<bool> g_dx12CleanupDeferred{false};

std::atomic<bool> g_initialized{false};
std::atomic<bool> g_imguiReady{false};
std::atomic<bool> g_bypassed{false};
std::atomic<bool> g_shuttingDown{false};
std::atomic<UINT> g_activeResizes{0};
bool g_imguiWin32Ready = false;
bool g_imguiDx12Ready = false;
thread_local bool t_inPresentHook = false;

class PresentHookGuard {
public:
  PresentHookGuard() noexcept : acquired_(!t_inPresentHook) {
    if (acquired_) {
      t_inPresentHook = true;
    }
  }

  ~PresentHookGuard() {
    if (acquired_) {
      t_inPresentHook = false;
    }
  }

  bool Acquired() const noexcept { return acquired_; }

private:
  bool acquired_;
};

class ResizeHookGuard {
public:
  ResizeHookGuard() noexcept {
    g_activeResizes.fetch_add(1, std::memory_order_acq_rel);
  }
  ~ResizeHookGuard() {
    g_activeResizes.fetch_sub(1, std::memory_order_acq_rel);
  }
};

void LogMsg(const char *level, const std::string &message) noexcept {
  try {
    LogCallback cb;
    {
      std::lock_guard<std::mutex> lock(g_callbackMutex);
      cb = g_logger;
    }
    if (cb) {
      cb(level, message);
    }
  } catch (...) {
  }
}

void LogBypassWarning(const std::string &reason) noexcept {
  if (!reason.empty()) {
    LogMsg("WARN", reason);
  }
  LogMsg("WARN", kBypassWarningMessage);
}

std::string FormatHwndHex(HWND hwnd) {
  char buf[32] = {};
  std::snprintf(
      buf, sizeof(buf), "0x%016llX",
      static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(hwnd)));
  return std::string(buf);
}

template <typename T> void SafeRelease(T *&ptr) noexcept {
  if (ptr != nullptr) {
    ptr->Release();
    ptr = nullptr;
  }
}

void DisableOverlayRenderingLocked(const char *reason) noexcept {
  if (!g_bypassed.exchange(true, std::memory_order_acq_rel)) {
    try {
      LogBypassWarning(reason);
    } catch (...) {
      OutputDebugStringA("SmoothGas: logging callback threw an exception.\n");
    }
  }
}

void DisableOverlayWithHrLocked(const char *operation, HRESULT hr) noexcept {
  char message[160] = {};
  std::snprintf(message, sizeof(message), "%s failed (HRESULT=0x%08lX).",
                operation, static_cast<unsigned long>(hr));
  DisableOverlayRenderingLocked(message);
}

bool SameComObject(IUnknown *left, IUnknown *right) noexcept {
  if (left == nullptr || right == nullptr) {
    return false;
  }

  IUnknown *leftIdentity = nullptr;
  IUnknown *rightIdentity = nullptr;
  const HRESULT leftHr = left->QueryInterface(IID_PPV_ARGS(&leftIdentity));
  const HRESULT rightHr = right->QueryInterface(IID_PPV_ARGS(&rightIdentity));
  const bool same = SUCCEEDED(leftHr) && SUCCEEDED(rightHr) &&
                    leftIdentity != nullptr && leftIdentity == rightIdentity;
  SafeRelease(leftIdentity);
  SafeRelease(rightIdentity);
  return same;
}

bool QueueUsesDevice(ID3D12CommandQueue *queue,
                     ID3D12Device *device) noexcept {
  if (queue == nullptr || device == nullptr ||
      queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
    return false;
  }

  ID3D12Device *queueDevice = nullptr;
  const HRESULT hr = queue->GetDevice(IID_PPV_ARGS(&queueDevice));
  const bool matches =
      SUCCEEDED(hr) && queueDevice != nullptr &&
      SameComObject(queueDevice, device);
  SafeRelease(queueDevice);
  return matches;
}

bool EnsureSwapChainDeviceLocked(IDXGISwapChain *pSwapChain) noexcept {
  ID3D12Device *swapChainDevice = nullptr;
  const HRESULT hr =
      pSwapChain->GetDevice(IID_PPV_ARGS(&swapChainDevice));
  if (FAILED(hr) || swapChainDevice == nullptr) {
    DisableOverlayWithHrLocked("IDXGISwapChain::GetDevice", hr);
    SafeRelease(swapChainDevice);
    return false;
  }

  if (g_d3d12Device == nullptr) {
    g_d3d12Device = swapChainDevice;
    return true;
  }

  const bool matches = SameComObject(g_d3d12Device, swapChainDevice);
  SafeRelease(swapChainDevice);
  if (!matches) {
    DisableOverlayRenderingLocked(
        "Swap-chain device changed; overlay rendering was disabled.");
  }
  return matches;
}

bool WaitForFenceValueLocked(UINT64 value, const char *operation) noexcept {
  if (value == 0) {
    return true;
  }
  if (g_d3d12Fence == nullptr || g_d3d12FenceEvent == nullptr) {
    DisableOverlayRenderingLocked("DX12 fence resources are unavailable.");
    return false;
  }

  const UINT64 completed = g_d3d12Fence->GetCompletedValue();
  if (completed == (std::numeric_limits<UINT64>::max)()) {
    DisableOverlayRenderingLocked("DX12 fence reports a removed device.");
    return false;
  }
  if (completed >= value) {
    return true;
  }

  if (!ResetEvent(g_d3d12FenceEvent)) {
    DisableOverlayRenderingLocked("Failed to reset the DX12 fence event.");
    return false;
  }
  const HRESULT hr =
      g_d3d12Fence->SetEventOnCompletion(value, g_d3d12FenceEvent);
  if (FAILED(hr)) {
    DisableOverlayWithHrLocked("ID3D12Fence::SetEventOnCompletion", hr);
    return false;
  }

  constexpr DWORD kFenceWaitTimeoutMs = 100;
  const DWORD waitResult =
      WaitForSingleObject(g_d3d12FenceEvent, kFenceWaitTimeoutMs);
  if (waitResult != WAIT_OBJECT_0) {
    char message[160] = {};
    std::snprintf(message, sizeof(message),
                  waitResult == WAIT_TIMEOUT
                      ? "Timed out waiting for the DX12 fence before %s."
                      : "Fence wait failed before %s.",
                  operation);
    DisableOverlayRenderingLocked(message);
    return false;
  }

  const UINT64 completedAfterWait = g_d3d12Fence->GetCompletedValue();
  if (completedAfterWait == (std::numeric_limits<UINT64>::max)() ||
      completedAfterWait < value) {
    DisableOverlayRenderingLocked("DX12 fence did not reach its target value.");
    return false;
  }
  return true;
}

bool SignalFenceLocked(UINT64 *outValue) noexcept {
  if (g_d3d12CommandQueue == nullptr || g_d3d12Fence == nullptr ||
      g_d3d12NextFenceValue >=
          (std::numeric_limits<UINT64>::max)() - 1) {
    DisableOverlayRenderingLocked("DX12 fence or command queue is unavailable.");
    return false;
  }

  const UINT64 value = ++g_d3d12NextFenceValue;
  const HRESULT hr = g_d3d12CommandQueue->Signal(g_d3d12Fence, value);
  if (FAILED(hr)) {
    DisableOverlayWithHrLocked("ID3D12CommandQueue::Signal", hr);
    return false;
  }
  *outValue = value;
  return true;
}

bool WaitForGpuIdleLocked() noexcept {
  if (g_d3d12NextFenceValue == 0) {
    return true;
  }
  UINT64 value = 0;
  return SignalFenceLocked(&value) &&
         WaitForFenceValueLocked(value, "releasing DX12 resources");
}

// SRV descriptor allocator for ImGui_ImplDX12_InitInfo
void ImGuiDx12SrvAlloc(ImGui_ImplDX12_InitInfo *info,
                       D3D12_CPU_DESCRIPTOR_HANDLE *outCpuHandle,
                       D3D12_GPU_DESCRIPTOR_HANDLE *outGpuHandle) {
  (void)info;
  if (outCpuHandle == nullptr || outGpuHandle == nullptr ||
      g_d3d12SrvHeap == nullptr || g_d3d12Device == nullptr) {
    return;
  }

  const UINT increment = g_d3d12Device->GetDescriptorHandleIncrementSize(
      D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const D3D12_CPU_DESCRIPTOR_HANDLE cpuStart =
      g_d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart();
  const D3D12_GPU_DESCRIPTOR_HANDLE gpuStart =
      g_d3d12SrvHeap->GetGPUDescriptorHandleForHeapStart();

  for (UINT offset = 0; offset < kMaxSrvDescriptorCount; ++offset) {
    const UINT idx = (g_d3d12SrvNextSearch + offset) % kMaxSrvDescriptorCount;
    if (idx < g_d3d12SrvFreeIndices.size() && g_d3d12SrvFreeIndices[idx]) {
      g_d3d12SrvFreeIndices[idx] = false;
      g_d3d12SrvNextSearch = (idx + 1) % kMaxSrvDescriptorCount;
      outCpuHandle->ptr = cpuStart.ptr + static_cast<SIZE_T>(idx) * increment;
      outGpuHandle->ptr = gpuStart.ptr + static_cast<UINT64>(idx) * increment;
      return;
    }
  }

  outCpuHandle->ptr = 0;
  outGpuHandle->ptr = 0;
}

void ImGuiDx12SrvFree(ImGui_ImplDX12_InitInfo *info,
                      D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle,
                      D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle) {
  (void)info;
  (void)gpuHandle;
  if (g_d3d12SrvHeap == nullptr || g_d3d12Device == nullptr ||
      cpuHandle.ptr == 0) {
    return;
  }

  const UINT increment = g_d3d12Device->GetDescriptorHandleIncrementSize(
      D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const SIZE_T cpuStart =
      g_d3d12SrvHeap->GetCPUDescriptorHandleForHeapStart().ptr;
  if (cpuHandle.ptr < cpuStart) {
    return;
  }

  const SIZE_T diff = cpuHandle.ptr - cpuStart;
  if (increment > 0 && (diff % increment) == 0) {
    const UINT idx = static_cast<UINT>(diff / increment);
    if (idx < g_d3d12SrvFreeIndices.size()) {
      g_d3d12SrvFreeIndices[idx] = true;
    }
  }
}

void ReleaseDx12FrameResourcesLocked() noexcept {
  for (Dx12FrameContext &ctx : g_d3d12Frames) {
    SafeRelease(ctx.renderTarget);
    SafeRelease(ctx.allocator);
  }
  g_d3d12Frames.clear();
  SafeRelease(g_d3d12CmdList);
}

bool CreateDx12FrameResourcesLocked(IDXGISwapChain *pSwapChain) {
  if (pSwapChain == nullptr || g_d3d12Device == nullptr ||
      g_d3d12RtvHeap == nullptr) {
    return false;
  }

  if (!WaitForGpuIdleLocked()) {
    return false;
  }
  ReleaseDx12FrameResourcesLocked();

  DXGI_SWAP_CHAIN_DESC desc{};
  if (FAILED(pSwapChain->GetDesc(&desc))) {
    return false;
  }

  const UINT bufferCount = (desc.BufferCount > 0) ? desc.BufferCount : 2;
  g_d3d12BufferCount = bufferCount;
  g_d3d12BackBufferFormat = desc.BufferDesc.Format;

  if (g_d3d12RtvDescriptorSize == 0) {
    g_d3d12RtvDescriptorSize = g_d3d12Device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  }

  g_d3d12Frames.resize(bufferCount);
  const D3D12_CPU_DESCRIPTOR_HANDLE rtvStart =
      g_d3d12RtvHeap->GetCPUDescriptorHandleForHeapStart();

  for (UINT i = 0; i < bufferCount; ++i) {
    Dx12FrameContext &ctx = g_d3d12Frames[i];
    if (FAILED(g_d3d12Device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ctx.allocator))) ||
        ctx.allocator == nullptr) {
      ReleaseDx12FrameResourcesLocked();
      return false;
    }

    ID3D12Resource *backBuffer = nullptr;
    if (FAILED(pSwapChain->GetBuffer(i, IID_PPV_ARGS(&backBuffer))) ||
        backBuffer == nullptr) {
      ReleaseDx12FrameResourcesLocked();
      return false;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = rtvStart;
    rtvHandle.ptr += static_cast<SIZE_T>(i) * g_d3d12RtvDescriptorSize;
    g_d3d12Device->CreateRenderTargetView(backBuffer, nullptr, rtvHandle);

    ctx.renderTarget = backBuffer;
    ctx.rtvHandle = rtvHandle;
  }

  if (FAILED(g_d3d12Device->CreateCommandList(
          0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_d3d12Frames[0].allocator,
          nullptr, IID_PPV_ARGS(&g_d3d12CmdList))) ||
      g_d3d12CmdList == nullptr) {
    ReleaseDx12FrameResourcesLocked();
    return false;
  }

  // Created in open state; close immediately so it can be reset cleanly per
  // frame.
  if (FAILED(g_d3d12CmdList->Close())) {
    ReleaseDx12FrameResourcesLocked();
    return false;
  }
  return true;
}

bool CleanupImGuiAndDeviceLocked() noexcept {
  if (!WaitForGpuIdleLocked()) {
    g_dx12CleanupDeferred.store(true, std::memory_order_release);
    return false;
  }

  g_imguiReady.store(false, std::memory_order_release);
  if (g_imguiDx12Ready) {
    ImGui_ImplDX12_Shutdown();
    g_imguiDx12Ready = false;
  }
  if (g_imguiWin32Ready) {
    ImGui_ImplWin32_Shutdown();
    g_imguiWin32Ready = false;
  }
  if (ImGui::GetCurrentContext() != nullptr) {
    ImGui::DestroyContext();
  }
  // The font atlas (menu font + large help-panel font) dies with the context.
  g_menuHelpFont = nullptr;

  ReleaseDx12FrameResourcesLocked();
  SafeRelease(g_d3d12RtvHeap);
  SafeRelease(g_d3d12SrvHeap);
  g_d3d12SrvFreeIndices.clear();
  g_d3d12SrvNextSearch = 0;
  g_d3d12RtvDescriptorSize = 0;
  g_d3d12BufferCount = 0;

  SafeRelease(g_d3d12Fence);
  if (g_d3d12FenceEvent != nullptr) {
    CloseHandle(g_d3d12FenceEvent);
    g_d3d12FenceEvent = nullptr;
  }
  g_d3d12NextFenceValue = 0;
  SafeRelease(g_d3d12CommandQueue);
  SafeRelease(g_d3d12Device);

  g_dx12CleanupDeferred.store(false, std::memory_order_release);
  g_gameWindow.store(nullptr, std::memory_order_release);
  return true;
}

bool IsDx12ModuleAvailable() noexcept {
  if (GetModuleHandleW(L"d3d12.dll") != nullptr) {
    return true;
  }
  return LoadLibraryW(L"d3d12.dll") != nullptr;
}

// Plain SEH-isolated helper (no C++ objects with destructors) to probe
// DX12 SwapChain + CommandQueue vtables safely.
bool QueryDummyDx12Vtables(void **outPresent, void **outPresent1,
                           void **outResizeBuffers, void **outExecuteCommandLists,
                           HRESULT *outHr) noexcept {
  if (outPresent == nullptr || outPresent1 == nullptr ||
      outResizeBuffers == nullptr ||
      outExecuteCommandLists == nullptr || outHr == nullptr) {
    return false;
  }
  *outPresent = nullptr;
  *outPresent1 = nullptr;
  *outResizeBuffers = nullptr;
  *outExecuteCommandLists = nullptr;
  *outHr = E_FAIL;

  if (!IsDx12ModuleAvailable()) {
    *outHr = HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    return false;
  }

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
      0, kDummyWindowClassName, L"SmoothGas DX12 Dummy", WS_OVERLAPPEDWINDOW, 0,
      0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
  if (dummyHwnd == nullptr) {
    if (registeredByUs) {
      UnregisterClassW(kDummyWindowClassName, wc.hInstance);
    }
    return false;
  }

  ID3D12Device *dummyDevice = nullptr;
  ID3D12CommandQueue *dummyQueue = nullptr;
  IDXGIFactory4 *dummyFactory = nullptr;
  IDXGISwapChain1 *dummySwapChain1 = nullptr;
  IDXGISwapChain3 *dummySwapChain3 = nullptr;
  bool ok = false;

#ifdef _MSC_VER
  __try {
#endif
    HRESULT hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0,
                                   IID_PPV_ARGS(&dummyDevice));
    *outHr = hr;
    if (SUCCEEDED(hr) && dummyDevice != nullptr) {
      D3D12_COMMAND_QUEUE_DESC queueDesc{};
      queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
      queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
      queueDesc.NodeMask = 0;

      hr = dummyDevice->CreateCommandQueue(&queueDesc,
                                           IID_PPV_ARGS(&dummyQueue));
      *outHr = hr;
      if (SUCCEEDED(hr) && dummyQueue != nullptr) {
        void **queueVtable = *reinterpret_cast<void ***>(dummyQueue);
        if (queueVtable != nullptr) {
          *outExecuteCommandLists =
              queueVtable[kCommandQueueExecuteCommandListsIndex];
        }

        hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&dummyFactory));
        *outHr = hr;
        if (SUCCEEDED(hr) && dummyFactory != nullptr) {
          DXGI_SWAP_CHAIN_DESC1 scd{};
          scd.BufferCount = 2;
          scd.Width = 2;
          scd.Height = 2;
          scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
          scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
          scd.SampleDesc.Count = 1;
          scd.SampleDesc.Quality = 0;
          scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

          hr = dummyFactory->CreateSwapChainForHwnd(
              dummyQueue, dummyHwnd, &scd, nullptr, nullptr, &dummySwapChain1);
          *outHr = hr;
          if (SUCCEEDED(hr) && dummySwapChain1 != nullptr) {
            void **swapChain1Vtable =
                *reinterpret_cast<void ***>(dummySwapChain1);
            if (swapChain1Vtable != nullptr) {
              *outPresent1 = swapChain1Vtable[kSwapChainPresent1Index];
            }

            if (SUCCEEDED(dummySwapChain1->QueryInterface(
                    IID_PPV_ARGS(&dummySwapChain3))) &&
                dummySwapChain3 != nullptr) {
              void **scVtable = *reinterpret_cast<void ***>(dummySwapChain3);
              if (scVtable != nullptr) {
                *outPresent = scVtable[kSwapChainPresentIndex];
                *outResizeBuffers = scVtable[kSwapChainResizeBuffersIndex];
                ok = (*outPresent != nullptr && *outResizeBuffers != nullptr &&
                      *outPresent1 != nullptr &&
                      *outExecuteCommandLists != nullptr);
              }
            } else {
              void **scVtable = *reinterpret_cast<void ***>(dummySwapChain1);
              if (scVtable != nullptr) {
                *outPresent = scVtable[kSwapChainPresentIndex];
                *outResizeBuffers = scVtable[kSwapChainResizeBuffersIndex];
                ok = (*outPresent != nullptr && *outResizeBuffers != nullptr &&
                      *outPresent1 != nullptr &&
                      *outExecuteCommandLists != nullptr);
              }
            }
          }
        }
      }
    }
#ifdef _MSC_VER
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    *outHr = E_UNEXPECTED;
    ok = false;
  }
#endif

  SafeRelease(dummySwapChain3);
  SafeRelease(dummySwapChain1);
  SafeRelease(dummyFactory);
  SafeRelease(dummyQueue);
  SafeRelease(dummyDevice);
  DestroyWindow(dummyHwnd);
  if (registeredByUs) {
    UnregisterClassW(kDummyWindowClassName, wc.hInstance);
  }

  return ok;
}

// Pixel size matching ImGui's embedded default font (ProggyClean) so the
// default and Cyrillic fonts render at a consistent scale.
constexpr float kMenuFontPixelSize = 13.0f;

// Help-panel font: ~1.5x the menu font so the side-panel descriptions read
// large and simple. Loaded from the same Latin+Cyrillic source as the menu
// font and used only via ImGui::PushFont inside the help panel.
constexpr float kMenuHelpFontPixelSize = kMenuFontPixelSize * 1.5f;

struct FontCandidate {
    wchar_t path[MAX_PATH];
    const char* source;
};

// ImGui 1.91.8 renders every glyph with a single font — the current font,
// io.Fonts->Fonts[0] — and has NO automatic cross-font glyph fallback: a glyph
// missing from that font is drawn as the font's '?' fallback character (see
// ImFont::FindGlyph / FallbackGlyph in imgui_draw.cpp). Adding a second font
// therefore does not make Cyrillic render; the text still comes from Fonts[0].
// To support Russian we must load ONE font that contains both Latin and Cyrillic
// glyphs and make it the primary (first) font. We load it with the persistent
// GetGlyphRangesCyrillic() range (Basic Latin + Cyrillic) so that single font
// covers the English and Russian menu text (including the native language names).
// io.FontGlobalScale (menuFontScale)
// keeps working with whichever font ends up loaded.
//
// A second, larger font (~1.5x) is loaded from the SAME Latin+Cyrillic source
// for the trainer-menu help panel. It is applied only via ImGui::PushFont
// inside the panel, so menu text keeps rendering with Fonts[0] as before.
//
// Candidates are probed in order:
//   a. SmoothGasFont.ttf next to SmoothGas.asi (user-provided override)
//   b. Windows system Arial (ships with every Windows install)
// If none is found the embedded default font (ProggyClean, Latin-only) is used
// as a fallback: English renders fine, Russian shows missing glyphs.
void LoadMenuFonts(ImGuiIO& io) {
    // Persistent glyph ranges covering Basic Latin + Latin Supplement (0x20-0xFF)
    // and Cyrillic (0x400-0x52F) — enough for the English and Russian menu text.
    // The array MUST be persistent: ImGui stores the GlyphRanges pointer and reads
    // it during the atlas build, so a stack-local array would dangle and crash
    // (imgui_draw.cpp explicitly warns that a non-persistent pointer is a user
    // error). GetGlyphRangesCyrillic() returns a static array, so the pointer
    // stays valid for the lifetime of the context.
    const ImWchar* glyphRanges = io.Fonts->GetGlyphRangesCyrillic();

    FontCandidate candidates[2];
    int candidateCount = 0;

    // a) User-provided override next to the plugin.
    wchar_t modulePath[MAX_PATH] = {};
    const DWORD moduleLen = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    if (moduleLen > 0 && moduleLen < MAX_PATH) {
        wchar_t* lastSlash = wcsrchr(modulePath, L'\\');
        if (lastSlash != nullptr) {
            *lastSlash = L'\0';  // keep the plugin directory with its separator
            swprintf(candidates[candidateCount].path, MAX_PATH,
                     L"%lsSmoothGasFont.ttf", modulePath);
            candidates[candidateCount].source = "SmoothGasFont.ttf next to the plugin";
            ++candidateCount;
        }
    }

    // b) Windows system Arial.
    wchar_t systemDir[MAX_PATH] = {};
    if (GetSystemWindowsDirectoryW(systemDir, MAX_PATH) > 0) {
        // GetSystemWindowsDirectoryW returns e.g. L"C:\Windows" with no
        // trailing separator; normalize it so the Fonts subpath joins
        // correctly (otherwise the probe path would be L"C:\WindowsFonts\arial.ttf").
        const size_t dirLen = wcslen(systemDir);
        if (dirLen > 0 && dirLen + 1 < MAX_PATH && systemDir[dirLen - 1] != L'\\') {
            systemDir[dirLen] = L'\\';
        }
        swprintf(candidates[candidateCount].path, MAX_PATH,
                 L"%lsFonts\\arial.ttf", systemDir);
        candidates[candidateCount].source = "Windows system Arial";
        ++candidateCount;
    }

    for (int i = 0; i < candidateCount; ++i) {
        if (GetFileAttributesW(candidates[i].path) == INVALID_FILE_ATTRIBUTES) {
            continue;
        }
        // ImGui 1.91.8 takes an ANSI filename (it opens the file with the
        // ANSI CRT APIs), so convert the wide path with the system code page.
        char narrowPath[MAX_PATH] = {};
        const int converted = WideCharToMultiByte(
            CP_ACP, 0, candidates[i].path, -1,
            narrowPath, MAX_PATH, nullptr, nullptr);
        if (converted == 0) {
            continue;
        }
        // Added FIRST so it becomes io.Fonts->Fonts[0] — the font ImGui renders
        // all menu text with. It carries both Latin and Cyrillic glyphs, so the
        // English and Russian menu (and the native language names) all render.
        ImFont* font = io.Fonts->AddFontFromFileTTF(
            narrowPath, kMenuFontPixelSize, nullptr, glyphRanges);
        if (font != nullptr) {
            LogMsg("INFO", std::string("Loaded menu font (Latin+Cyrillic): ") +
                           candidates[i].source + ".");
            // Large help-panel font from the same Latin+Cyrillic source so the
            // Russian descriptions keep full glyph coverage. It is applied
            // only via PushFont inside the help panel; the menu's own text
            // rendering (Fonts[0]) is untouched.
            g_menuHelpFont = io.Fonts->AddFontFromFileTTF(
                narrowPath, kMenuHelpFontPixelSize, nullptr, glyphRanges);
            if (g_menuHelpFont != nullptr) {
                LogMsg("INFO", "Loaded large help-panel font (Latin+Cyrillic).");
            } else {
                LogMsg("WARN", "Help-panel font load failed; panel falls back to the menu font.");
            }
            return;
        }
    }

    // No Latin+Cyrillic font available: fall back to the embedded default
    // (ProggyClean, Latin-only). English renders fine; Russian shows '?'.
    io.Fonts->AddFontDefault();
    LogMsg("WARN", "No Latin+Cyrillic font found; Russian menu text may render as missing glyphs (English unaffected).");
}

bool InitImGuiForDx12Locked(IDXGISwapChain *pSwapChain, HWND *outWindow) {
  if (pSwapChain == nullptr || g_d3d12Device == nullptr) {
    return false;
  }

  ID3D12CommandQueue *queue = g_d3d12CommandQueue;
  if (queue == nullptr) {
    return false;
  }

  DXGI_SWAP_CHAIN_DESC desc{};
  if (FAILED(pSwapChain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
    LogBypassWarning("Failed to retrieve DX12 IDXGISwapChain output window.");
    return false;
  }

  if (!QueueUsesDevice(queue, g_d3d12Device)) {
    if (!g_loggedRejectedQueue.exchange(true, std::memory_order_acq_rel)) {
      LogMsg("WARN", "Rejected DX12 command queue: device mismatch.");
    }
    SafeRelease(g_d3d12CommandQueue);
    return false;
  }
  ID3D12Device *device = g_d3d12Device;

  const UINT bufferCount = (desc.BufferCount > 0) ? desc.BufferCount : 2;

  D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
  rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtvHeapDesc.NumDescriptors = bufferCount;
  rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
  rtvHeapDesc.NodeMask = 0;

  ID3D12DescriptorHeap *rtvHeap = nullptr;
  if (FAILED(
          device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvHeap))) ||
      rtvHeap == nullptr) {
    SafeRelease(rtvHeap);
    LogBypassWarning("Failed to create DX12 RTV descriptor heap.");
    return false;
  }

  D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc{};
  srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  srvHeapDesc.NumDescriptors = kMaxSrvDescriptorCount;
  srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  srvHeapDesc.NodeMask = 0;

  ID3D12DescriptorHeap *srvHeap = nullptr;
  if (FAILED(
          device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&srvHeap))) ||
      srvHeap == nullptr) {
    rtvHeap->Release();
    LogBypassWarning("Failed to create DX12 SRV descriptor heap.");
    return false;
  }

  g_d3d12RtvHeap = rtvHeap;
  g_d3d12SrvHeap = srvHeap;
  g_d3d12SrvFreeIndices.assign(kMaxSrvDescriptorCount, true);
  g_d3d12SrvNextSearch = 0;
  g_gameWindow.store(desc.OutputWindow, std::memory_order_release);

  HRESULT hr = device->CreateFence(
      0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_d3d12Fence));
  if (FAILED(hr) || g_d3d12Fence == nullptr) {
    LogBypassWarning("Failed to create the DX12 frame fence.");
    CleanupImGuiAndDeviceLocked();
    return false;
  }
  g_d3d12FenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (g_d3d12FenceEvent == nullptr) {
    LogBypassWarning("Failed to create the DX12 frame-fence event.");
    CleanupImGuiAndDeviceLocked();
    return false;
  }
  g_d3d12NextFenceValue = 0;

  if (!CreateDx12FrameResourcesLocked(pSwapChain)) {
    CleanupImGuiAndDeviceLocked();
    LogBypassWarning("Failed to create DX12 frame resources for overlay.");
    return false;
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  // The trainer menu implements its own keyboard/gamepad navigation layer
  // (arrow keys + XInput) with debounced hold-to-repeat; ImGui's built-in
  // keyboard navigation is intentionally left off to avoid double handling.
  io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
  ImGui::StyleColorsDark();

  // Fonts: ProggyClean (Latin) stays first so the English UI is unchanged;
  // a Cyrillic-capable font is added for Russian menu text with a graceful
  // fallback to the default font when no TTF is available.
  LoadMenuFonts(io);

  if (!ImGui_ImplWin32_Init(desc.OutputWindow)) {
    CleanupImGuiAndDeviceLocked();
    LogBypassWarning("ImGui_ImplWin32_Init failed for DX12.");
    return false;
  }
  g_imguiWin32Ready = true;

  ImGui_ImplDX12_InitInfo initInfo{};
  initInfo.Device = g_d3d12Device;
  initInfo.CommandQueue = queue;
  initInfo.NumFramesInFlight = static_cast<int>(g_d3d12BufferCount);
  initInfo.RTVFormat = g_d3d12BackBufferFormat;
  initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
  initInfo.SrvDescriptorHeap = g_d3d12SrvHeap;
  initInfo.SrvDescriptorAllocFn = &ImGuiDx12SrvAlloc;
  initInfo.SrvDescriptorFreeFn = &ImGuiDx12SrvFree;

  if (!ImGui_ImplDX12_Init(&initInfo)) {
    CleanupImGuiAndDeviceLocked();
    LogBypassWarning("ImGui_ImplDX12_Init failed.");
    return false;
  }
  g_imguiDx12Ready = true;

  g_imguiReady.store(true, std::memory_order_release);
  if (outWindow != nullptr) {
    *outWindow = desc.OutputWindow;
  }
  LogMsg("INFO", "Dear ImGui initialized with Win32 and DirectX 12 backends.");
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
  if (g_present1Hooked && g_targetPresent1 != nullptr) {
    MH_DisableHook(g_targetPresent1);
    MH_RemoveHook(g_targetPresent1);
    g_present1Hooked = false;
    g_targetPresent1 = nullptr;
    g_origPresent1 = nullptr;
  }
  if (g_resizeBuffersHooked && g_targetResizeBuffers != nullptr) {
    MH_DisableHook(g_targetResizeBuffers);
    MH_RemoveHook(g_targetResizeBuffers);
    g_resizeBuffersHooked = false;
    g_targetResizeBuffers = nullptr;
    g_origResizeBuffers = nullptr;
  }
  if (g_executeCommandListsHooked && g_targetExecuteCommandLists != nullptr) {
    MH_DisableHook(g_targetExecuteCommandLists);
    MH_RemoveHook(g_targetExecuteCommandLists);
    g_executeCommandListsHooked = false;
    g_targetExecuteCommandLists = nullptr;
    g_origExecuteCommandLists = nullptr;
  }
  if (g_minHookInitializedByUs) {
    MH_Uninitialize();
    g_minHookInitializedByUs = false;
  }
}

void RenderImGuiFrame(IDXGISwapChain *pSwapChain,
                      std::atomic<bool> &loggedFirstPresent,
                      const char *entryPoint) {
  HWND newlyReadyWindow = nullptr;

  if (!loggedFirstPresent.exchange(true, std::memory_order_acq_rel)) {
    HWND hwnd = g_gameWindow.load(std::memory_order_acquire);
    if (hwnd == nullptr && pSwapChain != nullptr) {
      DXGI_SWAP_CHAIN_DESC desc{};
      if (SUCCEEDED(pSwapChain->GetDesc(&desc))) {
        hwnd = desc.OutputWindow;
      }
    }
    LogMsg("INFO", std::string("First DX12 ") + entryPoint +
                       " hit, HWND=" + FormatHwndHex(hwnd));
  }

  {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (g_shuttingDown.load(std::memory_order_acquire) ||
        g_bypassed.load(std::memory_order_acquire) ||
        g_activeResizes.load(std::memory_order_acquire) != 0) {
      return;
    }

    if (pSwapChain == nullptr || !EnsureSwapChainDeviceLocked(pSwapChain)) {
      return;
    }

    ID3D12CommandQueue *queue = g_d3d12CommandQueue;
    if (queue != nullptr && !QueueUsesDevice(queue, g_d3d12Device)) {
      if (!g_loggedRejectedQueue.exchange(true, std::memory_order_acq_rel)) {
        LogMsg("WARN", "Rejected DX12 command queue: device mismatch.");
      }
      SafeRelease(g_d3d12CommandQueue);
      DisableOverlayRenderingLocked(
          "DX12 command queue no longer matches the swap-chain device.");
      return;
    }
    if (queue == nullptr) {
      return;
    }

    if (!g_imguiReady.load(std::memory_order_acquire)) {
      if (!InitImGuiForDx12Locked(pSwapChain, &newlyReadyWindow)) {
        DisableOverlayRenderingLocked("Failed to initialize the DX12 overlay.");
        return;
      }
    } else if (g_d3d12Frames.empty() || g_d3d12CmdList == nullptr) {
      if (!CreateDx12FrameResourcesLocked(pSwapChain)) {
        DisableOverlayRenderingLocked(
            "Failed to recreate DX12 frame resources.");
        return;
      }
    }

    if (queue == nullptr || g_d3d12Frames.empty() ||
        g_d3d12CmdList == nullptr) {
      return;
    }

    UINT frameIndex = 0;
    IDXGISwapChain3 *swapChain3 = nullptr;
    const HRESULT swapChain3Hr =
        pSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3));
    if (FAILED(swapChain3Hr) || swapChain3 == nullptr) {
      SafeRelease(swapChain3);
      DisableOverlayWithHrLocked(
          "IDXGISwapChain::QueryInterface(IDXGISwapChain3)", swapChain3Hr);
      return;
    }
    frameIndex = swapChain3->GetCurrentBackBufferIndex();
    swapChain3->Release();
    if (frameIndex >= g_d3d12Frames.size()) {
      DisableOverlayRenderingLocked(
          "Swap-chain backbuffer index exceeded the overlay frame count.");
      return;
    }

    Dx12FrameContext &frameCtx = g_d3d12Frames[frameIndex];
    if (frameCtx.allocator == nullptr || frameCtx.renderTarget == nullptr) {
      DisableOverlayRenderingLocked(
          "DX12 overlay frame resources are unavailable.");
      return;
    }
    if (!WaitForFenceValueLocked(frameCtx.fenceValue,
                                 "resetting a frame allocator")) {
      return;
    }

    ImGui_ImplDX12_NewFrame();
    {
        // ImGui's Win32 backend samples real key state for modifier workarounds
        // (IsVkDown); mark this thread trusted so the trainer-menu keyboard
        // isolation never blinds the backend's own sampling.
        InputHook::TrustedKeyStateScope trustedKeyState;
        ImGui_ImplWin32_NewFrame();
    }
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

    HRESULT hr = frameCtx.allocator->Reset();
    if (FAILED(hr)) {
      DisableOverlayWithHrLocked("ID3D12CommandAllocator::Reset", hr);
      return;
    }
    hr = g_d3d12CmdList->Reset(frameCtx.allocator, nullptr);
    if (FAILED(hr)) {
      DisableOverlayWithHrLocked("ID3D12GraphicsCommandList::Reset", hr);
      return;
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = frameCtx.renderTarget;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_d3d12CmdList->ResourceBarrier(1, &barrier);

    g_d3d12CmdList->OMSetRenderTargets(1, &frameCtx.rtvHandle, FALSE,
                                        nullptr);
    ID3D12DescriptorHeap *heaps[1] = {g_d3d12SrvHeap};
    g_d3d12CmdList->SetDescriptorHeaps(1, heaps);

    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_d3d12CmdList);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_d3d12CmdList->ResourceBarrier(1, &barrier);

    hr = g_d3d12CmdList->Close();
    if (FAILED(hr)) {
      DisableOverlayWithHrLocked("ID3D12GraphicsCommandList::Close", hr);
      return;
    }

    ID3D12CommandList *cmdLists[1] = {g_d3d12CmdList};
    const FnExecuteCommandLists origExec = g_origExecuteCommandLists;
    if (origExec == nullptr) {
      DisableOverlayRenderingLocked(
          "Original ExecuteCommandLists function is unavailable.");
      return;
    }
    origExec(queue, 1, cmdLists);

    UINT64 fenceValue = 0;
    if (SignalFenceLocked(&fenceValue)) {
      frameCtx.fenceValue = fenceValue;
    }
  }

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

void STDMETHODCALLTYPE DetourExecuteCommandLists(
    ID3D12CommandQueue *pCommandQueue, UINT numCommandLists,
    ID3D12CommandList *const *ppCommandLists) {
  const FnExecuteCommandLists orig = g_origExecuteCommandLists;

  if (!t_inPresentHook) {
    try {
      std::lock_guard<std::mutex> lock(g_renderMutex);
      if (pCommandQueue != nullptr && g_d3d12CommandQueue == nullptr &&
          g_d3d12Device != nullptr &&
          !g_shuttingDown.load(std::memory_order_acquire) &&
          !g_bypassed.load(std::memory_order_acquire)) {
        if (pCommandQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
          if (QueueUsesDevice(pCommandQueue, g_d3d12Device)) {
            pCommandQueue->AddRef();
            g_d3d12CommandQueue = pCommandQueue;
            if (!g_loggedCapturedQueue.exchange(
                    true, std::memory_order_acq_rel)) {
              LogMsg("INFO", "Captured matching DIRECT DX12 command queue.");
            }
          } else if (!g_loggedRejectedQueue.exchange(
                         true, std::memory_order_acq_rel)) {
            LogMsg(
                "WARN",
                "Rejected DIRECT DX12 queue: device mismatch or unavailable.");
          }
        }
      }
    } catch (...) {
          DisableOverlayRenderingLocked(
              "Exception while validating a DX12 command queue.");
    }
  }

  if (orig != nullptr) {
    orig(pCommandQueue, numCommandLists, ppCommandLists);
  }
}

void RenderImGuiFrameSafely(IDXGISwapChain *pSwapChain,
                            std::atomic<bool> &loggedFirstPresent,
                            const char *entryPoint) {
  PresentHookGuard guard;
  if (!guard.Acquired()) {
    return;
  }

  try {
    RenderImGuiFrame(pSwapChain, loggedFirstPresent, entryPoint);
  } catch (const std::exception &ex) {
    g_bypassed.store(true, std::memory_order_release);
    try {
      std::lock_guard<std::mutex> lock(g_renderMutex);
      CleanupImGuiAndDeviceLocked();
    } catch (...) {
    }
    try {
      LogBypassWarning(std::string("Exception during render frame: ") +
                       ex.what());
    } catch (...) {
    }
  } catch (...) {
    g_bypassed.store(true, std::memory_order_release);
    try {
      std::lock_guard<std::mutex> lock(g_renderMutex);
      CleanupImGuiAndDeviceLocked();
    } catch (...) {
    }
    LogBypassWarning("Unknown exception during render frame.");
  }
}

HRESULT STDMETHODCALLTYPE DetourPresent(IDXGISwapChain *pSwapChain,
                                        UINT syncInterval, UINT flags) {
  const FnPresent orig = g_origPresent;
  if (orig == nullptr) {
    return E_FAIL;
  }

  if (!g_bypassed.load(std::memory_order_acquire) &&
      !g_shuttingDown.load(std::memory_order_acquire)) {
    RenderImGuiFrameSafely(pSwapChain, g_loggedFirstDx12Present, "Present");
  }

  return orig(pSwapChain, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE DetourPresent1(
    IDXGISwapChain1 *pSwapChain, UINT syncInterval, UINT flags,
    const DXGI_PRESENT_PARAMETERS *pPresentParameters) {
  const FnPresent1 orig = g_origPresent1;
  if (orig == nullptr) {
    return E_FAIL;
  }

  if (!g_bypassed.load(std::memory_order_acquire) &&
      !g_shuttingDown.load(std::memory_order_acquire)) {
    RenderImGuiFrameSafely(pSwapChain, g_loggedFirstDx12Present1, "Present1");
  }

  return orig(pSwapChain, syncInterval, flags, pPresentParameters);
}

HRESULT STDMETHODCALLTYPE DetourResizeBuffers(IDXGISwapChain *pSwapChain,
                                              UINT bufferCount, UINT width,
                                              UINT height,
                                              DXGI_FORMAT newFormat,
                                              UINT swapChainFlags) {
  const FnResizeBuffers orig = g_origResizeBuffers;
  if (orig == nullptr) {
    return E_FAIL;
  }

  std::lock_guard<std::mutex> resizeLock(g_resizeMutex);
  ResizeHookGuard resizeGuard;
  bool frameResourcesReleased = false;
  try {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (WaitForGpuIdleLocked()) {
      ReleaseDx12FrameResourcesLocked();
      frameResourcesReleased = true;
    } else {
      DisableOverlayRenderingLocked(
          "Overlay GPU work did not finish before ResizeBuffers; resources retained.");
    }
  } catch (...) {
    DisableOverlayRenderingLocked(
        "Exception while releasing DX12 resources for ResizeBuffers.");
  }

  const HRESULT hr =
      orig(pSwapChain, bufferCount, width, height, newFormat, swapChainFlags);

  if (SUCCEEDED(hr) && g_imguiReady.load(std::memory_order_acquire) &&
      !g_bypassed.load(std::memory_order_acquire) &&
      !g_shuttingDown.load(std::memory_order_acquire)) {
    if (!frameResourcesReleased) {
      DisableOverlayRenderingLocked(
          "Overlay resources could not be safely recreated after ResizeBuffers.");
      return hr;
    }
    try {
      std::lock_guard<std::mutex> lock(g_renderMutex);
      if (!CreateDx12FrameResourcesLocked(pSwapChain)) {
        DisableOverlayRenderingLocked(
            "Failed to recreate DX12 frame resources after ResizeBuffers.");
      }
    } catch (...) {
      DisableOverlayRenderingLocked(
          "Exception while recreating DX12 resources after ResizeBuffers.");
    }
  }

  return hr;
}

} // namespace

bool Initialize(LogCallback logger) {
  {
    std::lock_guard<std::mutex> lock(g_callbackMutex);
    g_logger = std::move(logger);
  }

  if (g_initialized.load(std::memory_order_acquire)) {
    return !g_bypassed.load(std::memory_order_acquire);
  }

  if (g_dx12CleanupDeferred.load(std::memory_order_acquire)) {
    g_bypassed.store(true, std::memory_order_release);
    g_initialized.store(true, std::memory_order_release);
    LogBypassWarning(
        "Previous DX12 resources could not be drained; refusing to reinitialize.");
    return false;
  }

  g_shuttingDown.store(false, std::memory_order_release);
  g_bypassed.store(false, std::memory_order_release);
  g_loggedCapturedQueue.store(false, std::memory_order_release);
  g_loggedRejectedQueue.store(false, std::memory_order_release);
  g_loggedFirstDx12Present.store(false, std::memory_order_release);
  g_loggedFirstDx12Present1.store(false, std::memory_order_release);

  try {
    void *presentAddr = nullptr;
    void *present1Addr = nullptr;
    void *resizeBuffersAddr = nullptr;
    void *execCmdListsAddr = nullptr;
    HRESULT dx12Hr = E_FAIL;

    if (!QueryDummyDx12Vtables(&presentAddr, &present1Addr, &resizeBuffersAddr,
                               &execCmdListsAddr, &dx12Hr)) {
      g_bypassed.store(true, std::memory_order_release);
      g_initialized.store(true, std::memory_order_release);
      LogBypassWarning("DX12 dummy SwapChain probe failed (HRESULT=" +
                       std::to_string(static_cast<long>(dx12Hr)) + ").");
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

    const MH_STATUS createPresent =
        MH_CreateHook(presentAddr, reinterpret_cast<void *>(&DetourPresent),
                      reinterpret_cast<void **>(&g_origPresent));
    if (createPresent != MH_OK) {
      RemoveInstalledHooks();
      g_bypassed.store(true, std::memory_order_release);
      g_initialized.store(true, std::memory_order_release);
      LogBypassWarning(
          "MH_CreateHook failed for IDXGISwapChain::Present (status=" +
          std::to_string(static_cast<int>(createPresent)) + ").");
      return false;
    }
    g_targetPresent = presentAddr;
    g_presentHooked = true;

    const MH_STATUS createPresent1 =
        MH_CreateHook(present1Addr, reinterpret_cast<void *>(&DetourPresent1),
                      reinterpret_cast<void **>(&g_origPresent1));
    if (createPresent1 != MH_OK) {
      RemoveInstalledHooks();
      g_bypassed.store(true, std::memory_order_release);
      g_initialized.store(true, std::memory_order_release);
      LogBypassWarning(
          "MH_CreateHook failed for IDXGISwapChain1::Present1 (status=" +
          std::to_string(static_cast<int>(createPresent1)) + ").");
      return false;
    }
    g_targetPresent1 = present1Addr;
    g_present1Hooked = true;

    const MH_STATUS createResize = MH_CreateHook(
        resizeBuffersAddr, reinterpret_cast<void *>(&DetourResizeBuffers),
        reinterpret_cast<void **>(&g_origResizeBuffers));
    if (createResize != MH_OK) {
      RemoveInstalledHooks();
      g_bypassed.store(true, std::memory_order_release);
      g_initialized.store(true, std::memory_order_release);
      LogBypassWarning(
          "MH_CreateHook failed for IDXGISwapChain::ResizeBuffers (status=" +
          std::to_string(static_cast<int>(createResize)) + ").");
      return false;
    }
    g_targetResizeBuffers = resizeBuffersAddr;
    g_resizeBuffersHooked = true;

    const MH_STATUS createExec =
        MH_CreateHook(execCmdListsAddr,
                      reinterpret_cast<void *>(&DetourExecuteCommandLists),
                      reinterpret_cast<void **>(&g_origExecuteCommandLists));
    if (createExec != MH_OK) {
      RemoveInstalledHooks();
      g_bypassed.store(true, std::memory_order_release);
      g_initialized.store(true, std::memory_order_release);
      LogBypassWarning(
          "MH_CreateHook failed for ExecuteCommandLists (status=" +
          std::to_string(static_cast<int>(createExec)) + ").");
      return false;
    }
    g_targetExecuteCommandLists = execCmdListsAddr;
    g_executeCommandListsHooked = true;

    const MH_STATUS enablePresent = MH_EnableHook(g_targetPresent);
    const MH_STATUS enablePresent1 = MH_EnableHook(g_targetPresent1);
    const MH_STATUS enableResize = MH_EnableHook(g_targetResizeBuffers);
    const MH_STATUS enableExec = MH_EnableHook(g_targetExecuteCommandLists);

    if (enablePresent != MH_OK || enablePresent1 != MH_OK ||
        enableResize != MH_OK ||
        enableExec != MH_OK) {
      RemoveInstalledHooks();
      g_bypassed.store(true, std::memory_order_release);
      g_initialized.store(true, std::memory_order_release);
      LogBypassWarning("MH_EnableHook failed for render hooks.");
      return false;
    }

    g_initialized.store(true, std::memory_order_release);
    LogMsg("INFO", "DX12 render hook installed (Present #8, Present1 #22, "
                   "ResizeBuffers #13, ExecuteCommandLists #10).");
    return true;
  } catch (const std::exception &ex) {
    RemoveInstalledHooks();
    g_bypassed.store(true, std::memory_order_release);
    g_initialized.store(true, std::memory_order_release);
    LogBypassWarning(
        std::string("Exception during render hook initialization: ") +
        ex.what());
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

  const bool wasInitialized =
      g_initialized.exchange(false, std::memory_order_acq_rel);
  if (!wasInitialized &&
      !g_dx12CleanupDeferred.load(std::memory_order_acquire)) {
    return;
  }

  if (wasInitialized) {
    RemoveInstalledHooks();
  }

  bool cleaned = false;
  {
    std::lock_guard<std::mutex> resizeLock(g_resizeMutex);
    std::lock_guard<std::mutex> lock(g_renderMutex);
    cleaned = CleanupImGuiAndDeviceLocked();
  }

  if (cleaned) {
    g_bypassed.store(false, std::memory_order_release);
    LogMsg("INFO", "Render hook shut down cleanly.");
  } else {
    LogMsg("WARN",
           "DX12 resources retained because the GPU did not complete queued work.");
  }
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

ImFont* GetMenuHelpFont() noexcept {
  return g_menuHelpFont;
}

} // namespace SmoothGas::RenderHook
