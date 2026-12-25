#include "menu_help_panel.h"

#include <algorithm>
#include <chrono>
#include <string>

#include "i18n.h"
#include "imgui.h"
// FindWindowByName / ImGuiWindow / ImGuiContext wheel state live only in the
// internal header; the panel needs them to anchor to the trainer-menu window
// and to detect manual mouse-wheel scrolling of its own scroll area.
#include "imgui_internal.h"
#include "render_hook.h"

namespace SmoothGas::HelpPanel {
namespace {

// Panel layout constants.
constexpr float kPanelWidth = 360.0f;
constexpr float kEdgeMargin = 8.0f;        // keep the panel away from screen edges
constexpr float kMenuGap = 8.0f;           // gap between panel and trainer menu
constexpr float kBgAlpha = 0.55f;          // semi-transparent background
constexpr float kWindowRounding = 10.0f;

// Auto-scroll behavior: constant-speed ping-pong between top and bottom.
constexpr float kScrollSpeedPxPerSec = 35.0f;
constexpr float kWheelPauseSeconds = 4.0f;      // manual wheel pauses auto-scroll
constexpr float kMaxFrameDeltaSeconds = 0.1f;   // clamp dt after long stalls

// Window names. The "##" prefix keeps them id-only (no visible title text).
constexpr char kPanelWindowName[] = "##SmoothGasHelpPanel";
constexpr char kScrollChildName[] = "##SmoothGasHelpScroll";

// Panel content plus auto-scroll state. Reset()/content changes restart it.
std::string g_title;
std::string g_body;
float g_scrollPos = 0.0f;
int g_scrollDir = 1;                  // +1 = downward, -1 = upward
bool g_paused = false;
double g_pauseUntilSec = 0.0;         // wall-clock seconds when the pause ends

// Monotonic seconds since first use; used for wheel-pause timing.
double SecondsSinceStart() noexcept {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now() - start).count();
}

}  // namespace

void SetContent(const std::string& title, const std::string& body) {
    // Identical content keeps the current scroll position; any change
    // restarts the ping-pong from the top so new text reads from the start.
    if (title == g_title && body == g_body) {
        return;
    }
    g_title = title;
    g_body = body;
    g_scrollPos = 0.0f;
    g_scrollDir = 1;
    g_paused = false;
    g_pauseUntilSec = 0.0;
}

void Reset() {
    g_title.clear();
    g_body.clear();
    g_scrollPos = 0.0f;
    g_scrollDir = 1;
    g_paused = false;
    g_pauseUntilSec = 0.0;
}

void Render() {
    if (g_title.empty() && g_body.empty()) {
        return;
    }

    // The trainer menu must already have been rendered this frame: its live
    // window record is what we anchor the panel to.
    const ImGuiWindow* menu =
        ImGui::FindWindowByName(I18n::T(I18n::TextId::WindowTitle));
    if (menu == nullptr) {
        return;
    }

    const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
    const float panelWidth = std::min(kPanelWidth, displaySize.x - 2.0f * kEdgeMargin);
    const float panelHeight =
        std::min(menu->Size.y, displaySize.y - 2.0f * kEdgeMargin);

    // LEFT of the menu, clamped so the panel never leaves the screen.
    float x = menu->Pos.x - panelWidth - kMenuGap;
    float y = menu->Pos.y;
    x = std::clamp(x, kEdgeMargin, displaySize.x - panelWidth - kEdgeMargin);
    y = std::clamp(y, kEdgeMargin, displaySize.y - panelHeight - kEdgeMargin);

    // ---- Frame delta (clamped so stalls do not cause scroll jumps) ----
    static std::chrono::steady_clock::time_point prevFrame{};
    static bool hasPrevFrame = false;
    const auto now = std::chrono::steady_clock::now();
    float dt = 0.0f;
    if (hasPrevFrame) {
        dt = std::min(std::chrono::duration<double>(now - prevFrame).count(),
                      static_cast<double>(kMaxFrameDeltaSeconds));
    }
    prevFrame = now;
    hasPrevFrame = true;

    // ---- Auto-scroll state update ----
    // The scroll child's record holds the previous frame's final values.
    ImGuiWindow* scrollChild = ImGui::FindWindowByName(kScrollChildName);
    const float scrollMax = (scrollChild != nullptr) ? scrollChild->ScrollMax.y : 0.0f;

    // ImGui tracks which window the mouse wheel last scrolled; if that was
    // our scroll area this frame, the user is wheeling manually.
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (scrollChild != nullptr && g.WheelingWindowScrolledFrame == g.FrameCount &&
        g.WheelingWindow == scrollChild) {
        g_paused = true;
        g_pauseUntilSec = SecondsSinceStart() + kWheelPauseSeconds;
    }

    bool scrollActive = !g_body.empty() && scrollMax > 0.0f && !g_paused;
    if (scrollActive) {
        g_scrollPos += static_cast<float>(g_scrollDir * kScrollSpeedPxPerSec * dt);
        if (g_scrollPos >= scrollMax) {
            g_scrollPos = scrollMax;
            g_scrollDir = -1;
        } else if (g_scrollPos <= 0.0f) {
            g_scrollPos = 0.0f;
            g_scrollDir = 1;
        }
    } else if (g_paused && SecondsSinceStart() >= g_pauseUntilSec) {
        // Pause over: resume from wherever the user left the text.
        g_paused = false;
        g_scrollPos = std::clamp(scrollChild != nullptr ? scrollChild->Scroll.y : 0.0f,
                                 0.0f, scrollMax);
        if (g_scrollPos >= scrollMax) {
            g_scrollDir = -1;
        } else if (g_scrollPos <= 0.0f) {
            g_scrollDir = 1;
        }
    }

    // ---- Panel window ----
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, kWindowRounding);
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(panelWidth, panelHeight), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(kBgAlpha);
    // Consumed by Begin() even when it returns false, so it can never leak
    // into a later window; the child call below re-arms it for the child.
    if (scrollActive) {
        ImGui::SetNextWindowScroll(ImVec2(0.0f, g_scrollPos));
    }
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoNavFocus;  // keyboard navigation stays on the menu
    if (ImGui::Begin(kPanelWindowName, nullptr, flags)) {
        // Large help font, pushed only inside the panel; the menu keeps its
        // own font. Falls back to the menu font when no TTF was available.
        ImFont* helpFont = RenderHook::GetMenuHelpFont();
        if (helpFont != nullptr) {
            ImGui::PushFont(helpFont);
        }

        if (!g_title.empty()) {
            // TextWrapped, not TextUnformatted: raw text would draw one
            // unwrapped line running past the panel edge. The "%s" form keeps
            // literal '%' characters inside the text safe.
            ImGui::TextWrapped("%s", g_title.c_str());
            ImGui::Separator();
            ImGui::Spacing();
        }
        if (!g_body.empty()) {
            // Hidden-scrollbar child: the panel itself never scrolls, the
            // body does. Re-arm the scroll value so it lands on the child.
            if (scrollActive) {
                ImGui::SetNextWindowScroll(ImVec2(0.0f, g_scrollPos));
            }
            if (ImGui::BeginChild(kScrollChildName,
                                  ImVec2(0.0f, ImGui::GetContentRegionAvail().y),
                                  ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar |
                                      ImGuiWindowFlags_NoNavFocus)) {
                // Wraps at the child's width, so long descriptions become
                // multiple lines and the auto-scroll has something to scroll.
                ImGui::TextWrapped("%s", g_body.c_str());
                ImGui::EndChild();
            }
        }

        if (helpFont != nullptr) {
            ImGui::PopFont();
        }
        ImGui::End();
    }
    ImGui::PopStyleVar();
}

}  // namespace SmoothGas::HelpPanel