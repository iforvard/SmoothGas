#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"
#include "input_hook.h"
#include "overlay_skins.h"
#include "render_hook.h"
#include "trainer_menu.h"
#include "vehicle_detection.h"

#ifndef SMOOTHGAS_VERSION_STR
#define SMOOTHGAS_VERSION_STR "0.1.0"
#endif

namespace {

constexpr const char* kVersionString = SMOOTHGAS_VERSION_STR;
constexpr const wchar_t* kConfigFileName = L"SmoothGas.ini";
constexpr const wchar_t* kLogFileName = L"SmoothGas.log";

std::atomic<bool> g_initialized{false};
std::atomic<bool> g_shutdownRequested{false};
std::atomic<bool> g_threadExited{false};
std::atomic<HANDLE> g_shutdownEvent{nullptr};

std::mutex g_logMutex;
std::filesystem::path g_logPath;

std::filesystem::path GetModuleDirectory(HMODULE hModule) {
    std::vector<wchar_t> buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD copied = GetModuleFileNameW(hModule, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (copied == 0) {
            return std::filesystem::current_path();
        }
        if (copied < buffer.size()) {
            std::filesystem::path modulePath(std::wstring(buffer.data(), copied));
            return modulePath.parent_path();
        }
        if (buffer.size() >= 32768) {
            break;
        }
        buffer.resize(buffer.size() * 2, L'\0');
    }
    return std::filesystem::current_path();
}

void LogLine(const char* level, const std::string& message) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logPath.empty()) {
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char timestamp[64] = {};
    std::snprintf(
        timestamp,
        sizeof(timestamp),
        "%04u-%02u-%02u %02u:%02u:%02u.%03u",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond),
        static_cast<unsigned>(st.wMilliseconds)
    );

    std::ofstream out(g_logPath, std::ios::out | std::ios::app);
    if (!out.is_open()) {
        return;
    }
    out << '[' << timestamp << "] " << level << ": " << message << '\n';
}

std::string FormatKeyHex(uint32_t vk) {
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(vk & 0xFFu));
    return std::string(buf);
}

void SignalShutdown() {
    g_shutdownRequested.store(true, std::memory_order_release);
    const HANDLE evt = g_shutdownEvent.load(std::memory_order_acquire);
    if (evt != nullptr) {
        SetEvent(evt);
    }
}

DWORD WINAPI InitThread(LPVOID lpParam) {
    const auto hModule = static_cast<HMODULE>(lpParam);

    const std::filesystem::path moduleDir = GetModuleDirectory(hModule);
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_logPath = moduleDir / kLogFileName;
    }

    LogLine("INFO", std::string("SmoothGas v") + kVersionString + " worker thread started.");

    const std::filesystem::path configPath = moduleDir / kConfigFileName;
    auto& configManager = SmoothGas::ConfigManager::Instance();
    configManager.SetConfigPath(configPath);

    bool createdDefault = false;
    const bool loaded = configManager.LoadConfig(&createdDefault);
    if (!loaded) {
        LogLine("ERROR", "Configuration initialization failed: " + configManager.GetLastError());
    } else if (createdDefault) {
        LogLine("INFO", "SmoothGas.ini not found. Generated default configuration file.");
    } else {
        LogLine("INFO", "Loaded existing SmoothGas.ini successfully.");
    }

    const SmoothGas::ConfigData cfg = configManager.GetSnapshot();
    std::ostringstream summary;
    summary << "Active settings: "
            << "Mode=" << static_cast<int>(cfg.mode)
            << ", InputSource=" << static_cast<int>(cfg.inputSource)
            << ", GasKey=" << FormatKeyHex(cfg.gasKeyVirtualCode)
            << ", SecondaryGasKey=" << FormatKeyHex(cfg.secondaryGasKeyVirtualCode)
            << ", BrakeKey=" << FormatKeyHex(cfg.brakeKeyVirtualCode)
            << ", ToggleMenuKey=" << FormatKeyHex(cfg.toggleMenuKey)
            << ", EmergencyDisengageKey=" << FormatKeyHex(cfg.emergencyDisengageKey)
            << ", Presets=" << cfg.presetLevels.size();
    LogLine("INFO", summary.str());

    // Step 2: Initialize input API hooks and the throttle state machine.
    const bool inputReady = SmoothGas::InputHook::Initialize(
        [](const char* level, const std::string& message) {
            LogLine(level, message);
        }
    );
    if (!inputReady) {
        LogLine("ERROR", "Input hooking module failed to initialize.");
    }

    (void)SmoothGas::VehicleDetection::Initialize(
        hModule,
        [](const char* level, const std::string& message) {
            LogLine(level, message);
        }
    );

    // Step 4: Prepare trainer menu, WndProc input isolation, and render callbacks.
    SmoothGas::TrainerMenu::Initialize(
        [](const char* level, const std::string& message) {
            LogLine(level, message);
        }
    );
    SmoothGas::RenderHook::SetWindowReadyCallback(
        [](HWND gameWindow) {
            SmoothGas::TrainerMenu::AttachWindow(gameWindow);
        }
    );
    SmoothGas::RenderHook::SetRenderCallback(
        []() {
            SmoothGas::TrainerMenu::Render();
            SmoothGas::OverlaySkins::Render();
        }
    );

    // Step 3: Initialize DX12 SwapChain render hook and Dear ImGui (fail-safe).
    // Any failure bypasses only the render layer while input processing remains active.
    (void)SmoothGas::RenderHook::Initialize(
        [](const char* level, const std::string& message) {
            LogLine(level, message);
        }
    );

    const HANDLE evt = g_shutdownEvent.load(std::memory_order_acquire);
    if (evt != nullptr && !g_shutdownRequested.load(std::memory_order_acquire)) {
        WaitForSingleObject(evt, INFINITE);
    }

    // Restore WndProc first so no window messages invoke ImGui during teardown,
    // then shut down render and input hooks in reverse initialization order.
    SmoothGas::TrainerMenu::Shutdown();
    SmoothGas::RenderHook::Shutdown();
    SmoothGas::VehicleDetection::Shutdown();
    SmoothGas::InputHook::Shutdown();
    LogLine("INFO", "SmoothGas worker thread shutting down cleanly.");
    g_threadExited.store(true, std::memory_order_release);
    return 0;
}

}  // namespace

extern "C" __declspec(dllexport) const char* SmoothGas_GetVersion() {
    return kVersionString;
}

extern "C" __declspec(dllexport) void SmoothGas_RequestShutdown() {
    SignalShutdown();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReasonForCall, LPVOID lpReserved) {
    switch (ulReasonForCall) {
        case DLL_PROCESS_ATTACH: {
            DisableThreadLibraryCalls(hModule);

            bool expected = false;
            if (!g_initialized.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                return TRUE;
            }

            g_shutdownRequested.store(false, std::memory_order_release);
            g_threadExited.store(false, std::memory_order_release);

            HANDLE shutdownEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (shutdownEvent == nullptr) {
                g_initialized.store(false, std::memory_order_release);
                return FALSE;
            }
            g_shutdownEvent.store(shutdownEvent, std::memory_order_release);

            // Launch worker thread outside loader lock to safely perform file I/O and future hooks.
            HANDLE hThread = CreateThread(nullptr, 0, InitThread, hModule, 0, nullptr);
            if (hThread == nullptr) {
                g_shutdownEvent.store(nullptr, std::memory_order_release);
                CloseHandle(shutdownEvent);
                g_initialized.store(false, std::memory_order_release);
                return FALSE;
            }
            CloseHandle(hThread);
            break;
        }

        case DLL_PROCESS_DETACH: {
            SignalShutdown();

            // Never block or wait on threads inside DllMain (loader lock).
            // Only close the event handle on explicit FreeLibrary after the worker exited.
            if (lpReserved == nullptr && g_threadExited.load(std::memory_order_acquire)) {
                const HANDLE evt = g_shutdownEvent.exchange(nullptr, std::memory_order_acq_rel);
                if (evt != nullptr) {
                    CloseHandle(evt);
                }
            }
            break;
        }

        case DLL_THREAD_ATTACH:
        case DLL_THREAD_DETACH:
            break;
    }
    return TRUE;
}
