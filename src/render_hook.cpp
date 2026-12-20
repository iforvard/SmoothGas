#include "render_hook.h"

#include <d3d12.h>
#include <dxgi1_4.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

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
};

std::mutex g_callbackMutex;
std::mutex g_renderMutex;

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

// DX12 state
ID3D12Device *g_d3d12Device = nullptr;
std::atomic<ID3D12CommandQueue *> g_d3d12CommandQueue{nullptr};
ID3D12DescriptorHeap *g_d3d12RtvHeap = nullptr;
ID3D12DescriptorHeap *g_d3d12SrvHeap = nullptr;
ID3D12GraphicsCommandList *g_d3d12CmdList = nullptr;
UINT g_d3d12RtvDescriptorSize = 0;
UINT g_d3d12BufferCount = 0;
DXGI_FORMAT g_d3d12BackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
std::vector<Dx12FrameContext> g_d3d12Frames;
std::vector<bool> g_d3d12SrvFreeIndices;
UINT g_d3d12SrvNextSearch = 0;

std::atomic<bool> g_loggedCapturedQueue{false};
std::atomic<bool> g_loggedFirstDx12Present{false};
std::atomic<bool> g_loggedFirstDx12Present1{false};
std::atomic<bool> g_renderingDisabledForStabilityTest{true};

std::atomic<bool> g_initialized{false};
std::atomic<bool> g_imguiReady{false};
std::atomic<bool> g_bypassed{false};
std::atomic<bool> g_shuttingDown{false};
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

void LogMsg(const char *level, const std::string &message) {
  LogCallback cb;
  {
    std::lock_guard<std::mutex> lock(g_callbackMutex);
    cb = g_logger;
  }
  if (cb) {
    cb(level, message);
  }
}

void LogBypassWarning(const std::string &reason) {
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

bool CreateDx12FrameResourcesLocked(IDXGISwapChain *pSwapChain) noexcept {
  if (pSwapChain == nullptr || g_d3d12Device == nullptr ||
      g_d3d12RtvHeap == nullptr) {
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
  g_d3d12CmdList->Close();
  return true;
}

void CleanupImGuiAndDeviceLocked() noexcept {
  if (g_imguiReady.exchange(false, std::memory_order_acq_rel)) {
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    if (ImGui::GetCurrentContext() != nullptr) {
      ImGui::DestroyContext();
    }
  }

  ReleaseDx12FrameResourcesLocked();
  SafeRelease(g_d3d12RtvHeap);
  SafeRelease(g_d3d12SrvHeap);
  g_d3d12SrvFreeIndices.clear();
  g_d3d12SrvNextSearch = 0;
  g_d3d12RtvDescriptorSize = 0;
  g_d3d12BufferCount = 0;

  ID3D12CommandQueue *queue =
      g_d3d12CommandQueue.exchange(nullptr, std::memory_order_acq_rel);
  (void)queue;
  SafeRelease(g_d3d12Device);

  g_gameWindow.store(nullptr, std::memory_order_release);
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

bool InitImGuiForDx12Locked(IDXGISwapChain *pSwapChain, HWND *outWindow) {
  if (pSwapChain == nullptr) {
    return false;
  }

  ID3D12CommandQueue *queue =
      g_d3d12CommandQueue.load(std::memory_order_acquire);
  if (queue == nullptr) {
    // Wait until ExecuteCommandLists captures the game's live
    // ID3D12CommandQueue.
    return false;
  }

  DXGI_SWAP_CHAIN_DESC desc{};
  if (FAILED(pSwapChain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
    LogBypassWarning("Failed to retrieve DX12 IDXGISwapChain output window.");
    return false;
  }

  ID3D12Device *device = nullptr;
  if (FAILED(pSwapChain->GetDevice(IID_PPV_ARGS(&device))) ||
      device == nullptr) {
    LogBypassWarning("Failed to retrieve ID3D12Device from IDXGISwapChain.");
    return false;
  }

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
    device->Release();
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
    device->Release();
    LogBypassWarning("Failed to create DX12 SRV descriptor heap.");
    return false;
  }

  g_d3d12Device = device;
  g_d3d12RtvHeap = rtvHeap;
  g_d3d12SrvHeap = srvHeap;
  g_d3d12SrvFreeIndices.assign(kMaxSrvDescriptorCount, true);
  g_d3d12SrvNextSearch = 0;
  g_gameWindow.store(desc.OutputWindow, std::memory_order_release);

  if (!CreateDx12FrameResourcesLocked(pSwapChain)) {
    CleanupImGuiAndDeviceLocked();
    LogBypassWarning("Failed to create DX12 frame resources for overlay.");
    return false;
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  ImGui::StyleColorsDark();

  if (!ImGui_ImplWin32_Init(desc.OutputWindow)) {
    CleanupImGuiAndDeviceLocked();
    LogBypassWarning("ImGui_ImplWin32_Init failed for DX12.");
    return false;
  }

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
        g_bypassed.load(std::memory_order_acquire)) {
      return;
    }

    if (!g_imguiReady.load(std::memory_order_acquire)) {
      if (g_d3d12CommandQueue.load(std::memory_order_acquire) == nullptr) {
        return;
      }
      if (!InitImGuiForDx12Locked(pSwapChain, &newlyReadyWindow)) {
        g_bypassed.store(true, std::memory_order_release);
        return;
      }
    } else if (g_d3d12Frames.empty() || g_d3d12CmdList == nullptr) {
      if (!CreateDx12FrameResourcesLocked(pSwapChain)) {
        return;
      }
    }

    ID3D12CommandQueue *queue = g_d3d12CommandQueue.load(std::memory_order_acquire);
    if (queue == nullptr || g_d3d12Frames.empty() ||
        g_d3d12CmdList == nullptr) {
      return;
    }

    UINT frameIndex = 0;
    IDXGISwapChain3 *swapChain3 = nullptr;
    if (SUCCEEDED(pSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3))) &&
        swapChain3 != nullptr) {
      frameIndex = swapChain3->GetCurrentBackBufferIndex();
      swapChain3->Release();
    }
    if (frameIndex >= g_d3d12Frames.size()) {
      frameIndex = 0;
    }

    Dx12FrameContext &frameCtx = g_d3d12Frames[frameIndex];
    if (frameCtx.allocator == nullptr || frameCtx.renderTarget == nullptr) {
      return;
    }

    ImGui_ImplDX12_NewFrame();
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

    frameCtx.allocator->Reset();
    g_d3d12CmdList->Reset(frameCtx.allocator, nullptr);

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

    g_d3d12CmdList->Close();

    ID3D12CommandList *cmdLists[1] = {g_d3d12CmdList};
    const FnExecuteCommandLists origExec = g_origExecuteCommandLists;
    if (origExec != nullptr) {
      origExec(queue, 1, cmdLists);
    } else {
      queue->ExecuteCommandLists(1, cmdLists);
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

  if (pCommandQueue != nullptr &&
      !g_shuttingDown.load(std::memory_order_acquire) &&
      !g_bypassed.load(std::memory_order_acquire)) {
    D3D12_COMMAND_QUEUE_DESC desc = pCommandQueue->GetDesc();
    if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
      ID3D12CommandQueue *expected = nullptr;
      if (g_d3d12CommandQueue.compare_exchange_strong(
              expected, pCommandQueue, std::memory_order_acq_rel,
              std::memory_order_acquire)) {
        if (!g_loggedCapturedQueue.exchange(true, std::memory_order_acq_rel)) {
          LogMsg("INFO", "Captured ID3D12CommandQueue");
        }
      }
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
    {
      std::lock_guard<std::mutex> lock(g_renderMutex);
      CleanupImGuiAndDeviceLocked();
    }
    LogBypassWarning(std::string("Exception during render frame: ") +
                     ex.what());
  } catch (...) {
    g_bypassed.store(true, std::memory_order_release);
    {
      std::lock_guard<std::mutex> lock(g_renderMutex);
      CleanupImGuiAndDeviceLocked();
    }
    LogBypassWarning("Unknown exception during render frame.");
  }
}

void LogSkippedPresentOnce(IDXGISwapChain *pSwapChain,
                           std::atomic<bool> &loggedFirstPresent,
                           const char *entryPoint) {
  if (loggedFirstPresent.exchange(true, std::memory_order_acq_rel)) {
    return;
  }

  HWND hwnd = g_gameWindow.load(std::memory_order_acquire);
  if (hwnd == nullptr && pSwapChain != nullptr) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (SUCCEEDED(pSwapChain->GetDesc(&desc))) {
      hwnd = desc.OutputWindow;
    }
  }
  LogMsg("INFO", std::string("First DX12 ") + entryPoint +
                     " hit, HWND=" + FormatHwndHex(hwnd) +
                     "; overlay rendering skipped for stability test.");
}

HRESULT STDMETHODCALLTYPE DetourPresent(IDXGISwapChain *pSwapChain,
                                        UINT syncInterval, UINT flags) {
  const FnPresent orig = g_origPresent;
  if (orig == nullptr) {
    return E_FAIL;
  }

  if (!g_bypassed.load(std::memory_order_acquire) &&
      !g_shuttingDown.load(std::memory_order_acquire)) {
    if (g_renderingDisabledForStabilityTest.load(std::memory_order_acquire)) {
      LogSkippedPresentOnce(pSwapChain, g_loggedFirstDx12Present, "Present");
    } else {
      RenderImGuiFrameSafely(pSwapChain, g_loggedFirstDx12Present, "Present");
    }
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

  if (g_renderingDisabledForStabilityTest.load(std::memory_order_acquire)) {
    LogSkippedPresentOnce(pSwapChain, g_loggedFirstDx12Present1, "Present1");
  } else if (!g_bypassed.load(std::memory_order_acquire) &&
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

  {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    ReleaseDx12FrameResourcesLocked();
  }

  const HRESULT hr =
      orig(pSwapChain, bufferCount, width, height, newFormat, swapChainFlags);

  if (SUCCEEDED(hr) && g_imguiReady.load(std::memory_order_acquire) &&
      !g_bypassed.load(std::memory_order_acquire) &&
      !g_shuttingDown.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    CreateDx12FrameResourcesLocked(pSwapChain);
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

  g_shuttingDown.store(false, std::memory_order_release);
  g_bypassed.store(false, std::memory_order_release);
  g_loggedCapturedQueue.store(false, std::memory_order_release);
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

  if (!g_initialized.exchange(false, std::memory_order_acq_rel)) {
    return;
  }

  RemoveInstalledHooks();

  {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    CleanupImGuiAndDeviceLocked();
  }

  g_bypassed.store(false, std::memory_order_release);
  LogMsg("INFO", "Render hook shut down cleanly.");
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

} // namespace SmoothGas::RenderHook
