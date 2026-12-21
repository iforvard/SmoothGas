#include "overlay_skins.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

#include "config.h"
#include "gas_logic.h"
#include "imgui.h"
#include "input_hook.h"
#include "trainer_menu.h"

namespace SmoothGas::OverlaySkins {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

// Unified state color palette (specification Section 5.1).
constexpr ImU32 ColorU32(int r, int g, int b, float a) {
    const int alpha = static_cast<int>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    return IM_COL32(r, g, b, alpha);
}

constexpr ImVec4 kColGreen(46.0f / 255.0f, 160.0f / 255.0f, 67.0f / 255.0f, 1.0f);   // #2EA043
constexpr ImVec4 kColYellow(210.0f / 255.0f, 153.0f / 255.0f, 34.0f / 255.0f, 1.0f); // #D29922
constexpr ImVec4 kColRed(207.0f / 255.0f, 34.0f / 255.0f, 46.0f / 255.0f, 1.0f);     // #CF222E
constexpr ImVec4 kColCoast(84.0f / 255.0f, 93.0f / 255.0f, 104.0f / 255.0f, 1.0f);   // #545D68
constexpr ImVec4 kColLock(56.0f / 255.0f, 139.0f / 255.0f, 253.0f / 255.0f, 1.0f);   // #388BFD
constexpr ImVec4 kColPreset(240.0f / 255.0f, 136.0f / 255.0f, 62.0f / 255.0f, 1.0f); // #F0883E
constexpr ImVec4 kColIdle(110.0f / 255.0f, 118.0f / 255.0f, 129.0f / 255.0f, 1.0f);  // #6E7681

struct StatusBadgeInfo {
    std::string text;
    ImVec4 color;
};

struct OverlayBounds {
    ImVec2 minPos;
    ImVec2 maxPos;
};

bool g_isDragging = false;
bool g_dragMoved = false;
ImVec2 g_dragOffset(0.0f, 0.0f);

float GetElapsedSeconds() noexcept {
    static const auto kStart = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<float>(now - kStart).count();
}

ImU32 ToU32(const ImVec4& c, float alpha) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, std::clamp(alpha, 0.0f, 1.0f)));
}

ImVec4 LerpVec4(const ImVec4& a, const ImVec4& b, float t) {
    const float u = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(
        a.x + (b.x - a.x) * u,
        a.y + (b.y - a.y) * u,
        a.z + (b.z - a.z) * u,
        a.w + (b.w - a.w) * u
    );
}

// Interpolates green (#2EA043, 0..85) -> yellow (#D29922, 86..190) -> red (#CF222E, 191..255).
ImVec4 EvaluateThrottleColor(float rawGas0to255) {
    const float v = std::clamp(rawGas0to255, 0.0f, 255.0f);
    if (v <= 85.0f) {
        return LerpVec4(kColGreen, kColYellow, v / 85.0f);
    }
    if (v <= 190.0f) {
        return LerpVec4(kColYellow, kColRed, (v - 85.0f) / (190.0f - 85.0f));
    }
    return kColRed;
}

StatusBadgeInfo ResolveStatusBadge(const GasTelemetry& tel) {
    if (tel.cruiseState == CruiseState::HoldLock) {
        return {"LOCK", kColLock};
    }
    if (tel.cruiseState == CruiseState::TriplePreset) {
        return {"PRESET [" + std::to_string(tel.activePresetIndex + 1) + "]", kColPreset};
    }
    if (tel.isCoasting) {
        return {"COAST", kColCoast};
    }
    if (tel.outputGas > 0) {
        return {"GAS", kColGreen};
    }
    return {"IDLE", kColIdle};
}

std::string FormatValue(uint8_t value, OverlayUnits units, bool includeDenominator) {
    char buf[32] = {};
    if (units == OverlayUnits::Percentage) {
        const float pct = (static_cast<float>(value) / 255.0f) * 100.0f;
        std::snprintf(buf, sizeof(buf), "%.0f%%", static_cast<double>(pct));
    } else if (includeDenominator) {
        std::snprintf(buf, sizeof(buf), "%u / 255", static_cast<unsigned>(value));
    } else {
        std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(value));
    }
    return std::string(buf);
}

ImVec2 MeasureTextScaled(ImFont* font, float fontSize, const char* text) {
    return font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
}

void DrawTextScaled(ImDrawList* draw, ImFont* font, float fontSize, const ImVec2& pos, ImU32 color, const char* text) {
    draw->AddText(font, fontSize, pos, color, text);
}

ImU32 ResolveBorderColor(const GasTelemetry& tel, float alpha) {
    if (tel.cruiseState == CruiseState::HoldLock) {
        return ToU32(kColLock, alpha);
    }
    if (tel.cruiseState == CruiseState::TriplePreset) {
        return ToU32(kColPreset, alpha);
    }
    return ColorU32(255, 255, 255, alpha * 0.22f);
}

void DrawArcSegment(
    ImDrawList* draw,
    const ImVec2& center,
    float radius,
    float startAngleRad,
    float endAngleRad,
    ImU32 color,
    float thickness,
    int numSegments = 16
) {
    draw->PathClear();
    draw->PathArcTo(center, radius, startAngleRad, endAngleRad, numSegments);
    draw->PathStroke(color, 0, thickness);
}

// Skin 0: Linear Bar
OverlayBounds RenderLinearBar(
    ImDrawList* draw,
    const ConfigData& cfg,
    const GasTelemetry& tel,
    const StatusBadgeInfo& badge,
    float scale,
    float alpha
) {
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize() * scale;
    const float smallFontSize = fontSize * 0.85f;

    const float pad = 10.0f * scale;
    const float barWidth = 260.0f * scale;
    const float barHeight = 20.0f * scale;
    const float rounding = 4.0f * scale;

    const std::string valText = FormatValue(tel.outputGas, cfg.units, true);
    const ImVec2 valSize = MeasureTextScaled(font, fontSize, valText.c_str());
    const ImVec2 badgeSize = MeasureTextScaled(font, smallFontSize, badge.text.c_str());
    const float headerHeight = std::max(valSize.y, badgeSize.y) + 6.0f * scale;

    const ImVec2 pos(cfg.positionX, cfg.positionY);
    const ImVec2 size(barWidth + pad * 2.0f, barHeight + headerHeight + pad * 2.0f);
    const ImVec2 maxPos(pos.x + size.x, pos.y + size.y);

    const float borderThickness =
        (tel.cruiseState != CruiseState::None) ? (2.0f * scale) : (1.0f * scale);
    draw->AddRectFilled(pos, maxPos, ColorU32(22, 27, 34, alpha * 0.88f), 6.0f * scale);
    draw->AddRect(pos, maxPos, ResolveBorderColor(tel, alpha), 6.0f * scale, 0, borderThickness);

    // Top row: value readout (left) and status badge (right)
    DrawTextScaled(draw, font, fontSize, ImVec2(pos.x + pad, pos.y + pad),
                   ColorU32(240, 246, 252, alpha), valText.c_str());

    const float badgePadX = 6.0f * scale;
    const float badgePadY = 2.0f * scale;
    const ImVec2 bMin(
        maxPos.x - pad - badgeSize.x - badgePadX * 2.0f,
        pos.y + pad - badgePadY * 0.5f
    );
    const ImVec2 bMax(maxPos.x - pad, bMin.y + badgeSize.y + badgePadY * 2.0f);
    draw->AddRectFilled(bMin, bMax, ToU32(badge.color, alpha * 0.90f), 3.0f * scale);
    DrawTextScaled(draw, font, smallFontSize, ImVec2(bMin.x + badgePadX, bMin.y + badgePadY),
                   ColorU32(255, 255, 255, alpha), badge.text.c_str());

    // Progress bar track
    const ImVec2 barMin(pos.x + pad, pos.y + pad + headerHeight);
    const ImVec2 barMax(barMin.x + barWidth, barMin.y + barHeight);
    draw->AddRectFilled(barMin, barMax, ColorU32(48, 54, 61, alpha * 0.78f), rounding);

    // Subtle coast catch-up ghost bar showing decaying internal_gas
    if (tel.isCoasting && tel.internalGas > 0.0f) {
        const float ghostFrac = std::clamp(tel.internalGas / 255.0f, 0.0f, 1.0f);
        draw->AddRectFilled(
            barMin,
            ImVec2(barMin.x + barWidth * ghostFrac, barMax.y),
            ToU32(kColCoast, alpha * 0.65f),
            rounding
        );
    }

    // Active throttle fill
    const float fillFrac = std::clamp(static_cast<float>(tel.outputGas) / 255.0f, 0.0f, 1.0f);
    if (fillFrac > 0.002f) {
        const ImVec4 fillColor = EvaluateThrottleColor(static_cast<float>(tel.outputGas));
        draw->AddRectFilled(
            barMin,
            ImVec2(barMin.x + barWidth * fillFrac, barMax.y),
            ToU32(fillColor, alpha * 0.95f),
            rounding
        );
    }

    // White vertical tick markers at Triple-Tap preset positions (40% opacity)
    const ImU32 tickColor = ColorU32(255, 255, 255, alpha * 0.40f);
    for (uint8_t preset : cfg.presetLevels) {
        const float t = std::clamp(static_cast<float>(preset) / 255.0f, 0.0f, 1.0f);
        const float x = barMin.x + barWidth * t;
        draw->AddLine(ImVec2(x, barMin.y), ImVec2(x, barMax.y), tickColor, std::max(1.0f, 1.5f * scale));
    }

    draw->AddRect(barMin, barMax, ColorU32(255, 255, 255, alpha * 0.16f), rounding, 0, 1.0f);
    return {pos, maxPos};
}

// Skin 1: Analog Dial Gauge (135 deg to 405 deg = 270 deg sweep)
OverlayBounds RenderDialGauge(
    ImDrawList* draw,
    const ConfigData& cfg,
    const GasTelemetry& tel,
    const StatusBadgeInfo& badge,
    float scale,
    float alpha
) {
    ImFont* font = ImGui::GetFont();
    const float valFontSize = ImGui::GetFontSize() * scale * 1.15f;
    const float badgeFontSize = ImGui::GetFontSize() * scale * 0.78f;

    const float radius = 58.0f * scale;
    const float pad = 12.0f * scale;
    const float arcThickness = 4.0f * scale;

    const ImVec2 pos(cfg.positionX, cfg.positionY);
    const ImVec2 center(pos.x + radius + pad, pos.y + radius + pad);
    const ImVec2 maxPos(pos.x + (radius + pad) * 2.0f, pos.y + (radius + pad) * 2.0f);

    const float startDeg = 135.0f;
    const float sweepDeg = 270.0f;
    const float startRad = startDeg * kDegToRad;
    const float endRad = (startDeg + sweepDeg) * kDegToRad;

    // Circular translucent backing
    draw->AddCircleFilled(center, radius + pad * 0.7f, ColorU32(22, 27, 34, alpha * 0.85f), 48);
    if (tel.cruiseState == CruiseState::HoldLock) {
        draw->AddCircle(center, radius + pad * 0.7f, ToU32(kColLock, alpha), 48, 2.0f * scale);
    } else if (tel.cruiseState == CruiseState::TriplePreset) {
        draw->AddCircle(center, radius + pad * 0.7f, ToU32(kColPreset, alpha), 48, 2.0f * scale);
    } else {
        draw->AddCircle(center, radius + pad * 0.7f, ColorU32(255, 255, 255, alpha * 0.20f), 48, 1.0f);
    }

    // 4px background sector arc
    DrawArcSegment(draw, center, radius, startRad, endRad, ColorU32(60, 68, 77, alpha * 0.75f), arcThickness, 48);

    // Ghost arc for coasting internal_gas
    if (tel.isCoasting && tel.internalGas > 0.0f) {
        const float ghostFrac = std::clamp(tel.internalGas / 255.0f, 0.0f, 1.0f);
        DrawArcSegment(draw, center, radius, startRad, startRad + sweepDeg * ghostFrac * kDegToRad,
                       ToU32(kColCoast, alpha * 0.70f), arcThickness, 36);
    }

    // Active colored arc
    const float frac = std::clamp(static_cast<float>(tel.outputGas) / 255.0f, 0.0f, 1.0f);
    if (frac > 0.002f) {
        const float activeEndRad = startRad + (sweepDeg * frac) * kDegToRad;
        const ImVec4 activeColor = EvaluateThrottleColor(static_cast<float>(tel.outputGas));
        DrawArcSegment(draw, center, radius, startRad, activeEndRad,
                       ToU32(activeColor, alpha), arcThickness, 36);
    }

    // Preset tick markers along the outer arc (white, 40% opacity)
    const ImU32 tickColor = ColorU32(255, 255, 255, alpha * 0.40f);
    for (uint8_t preset : cfg.presetLevels) {
        const float t = std::clamp(static_cast<float>(preset) / 255.0f, 0.0f, 1.0f);
        const float ang = (startDeg + sweepDeg * t) * kDegToRad;
        const ImVec2 p0(center.x + (radius - 6.0f * scale) * std::cos(ang),
                        center.y + (radius - 6.0f * scale) * std::sin(ang));
        const ImVec2 p1(center.x + (radius + 5.0f * scale) * std::cos(ang),
                        center.y + (radius + 5.0f * scale) * std::sin(ang));
        draw->AddLine(p0, p1, tickColor, std::max(1.0f, 1.5f * scale));
    }

    // Trigonometric needle: X_end = X_c + R * cos(alpha), Y_end = Y_c + R * sin(alpha)
    const float needleValue = tel.isCoasting ? tel.internalGas : static_cast<float>(tel.outputGas);
    const float needleFrac = std::clamp(needleValue / 255.0f, 0.0f, 1.0f);
    const float needleAngle = (startDeg + sweepDeg * needleFrac) * kDegToRad;
    const float needleLen = radius - 8.0f * scale;
    const ImVec2 needleEnd(
        center.x + needleLen * std::cos(needleAngle),
        center.y + needleLen * std::sin(needleAngle)
    );
    const ImVec4 needleColor = tel.isCoasting ? kColCoast : EvaluateThrottleColor(needleValue);
    draw->AddLine(center, needleEnd, ToU32(needleColor, alpha), 2.5f * scale);
    draw->AddCircleFilled(center, 4.5f * scale, ColorU32(240, 246, 252, alpha), 16);

    // Center numeric readout
    const std::string valText = FormatValue(tel.outputGas, cfg.units, false);
    const ImVec2 valSize = MeasureTextScaled(font, valFontSize, valText.c_str());
    DrawTextScaled(draw, font, valFontSize,
                   ImVec2(center.x - valSize.x * 0.5f, center.y + 12.0f * scale),
                   ColorU32(240, 246, 252, alpha), valText.c_str());

    // English status badge at bottom of dial
    const ImVec2 badgeSize = MeasureTextScaled(font, badgeFontSize, badge.text.c_str());
    const float bPadX = 6.0f * scale;
    const float bPadY = 2.0f * scale;
    const ImVec2 bMin(center.x - badgeSize.x * 0.5f - bPadX, center.y + radius - badgeSize.y * 0.9f);
    const ImVec2 bMax(center.x + badgeSize.x * 0.5f + bPadX, bMin.y + badgeSize.y + bPadY * 2.0f);
    draw->AddRectFilled(bMin, bMax, ToU32(badge.color, alpha * 0.92f), 3.0f * scale);
    DrawTextScaled(draw, font, badgeFontSize, ImVec2(bMin.x + bPadX, bMin.y + bPadY),
                   ColorU32(255, 255, 255, alpha), badge.text.c_str());

    return {pos, maxPos};
}

// Skin 2: Rally Arc (24 independent segments with 2 deg gaps, 1.5 Hz pulse in LOCK)
OverlayBounds RenderRallyArc(
    ImDrawList* draw,
    const ConfigData& cfg,
    const GasTelemetry& tel,
    const StatusBadgeInfo& badge,
    float scale,
    float alpha
) {
    ImFont* font = ImGui::GetFont();
    const float valFontSize = ImGui::GetFontSize() * scale * 1.35f;
    const float badgeFontSize = ImGui::GetFontSize() * scale * 0.80f;

    constexpr int kSegmentCount = 24;
    constexpr float kGapDeg = 2.0f;
    constexpr float kStartDeg = 150.0f;
    constexpr float kTotalSweepDeg = 240.0f;
    constexpr float kSegSweepDeg =
        (kTotalSweepDeg - kGapDeg * static_cast<float>(kSegmentCount - 1)) /
        static_cast<float>(kSegmentCount);

    const float radius = 64.0f * scale;
    const float segThickness = 11.0f * scale;
    const float pad = 16.0f * scale;

    const ImVec2 pos(cfg.positionX, cfg.positionY);
    const ImVec2 center(pos.x + radius + pad, pos.y + radius + pad);
    const float boxHeight = radius + pad * 2.0f + 26.0f * scale;
    const ImVec2 maxPos(pos.x + (radius + pad) * 2.0f, pos.y + boxHeight);

    draw->AddRectFilled(pos, maxPos, ColorU32(22, 27, 34, alpha * 0.82f), 10.0f * scale);
    draw->AddRect(pos, maxPos, ResolveBorderColor(tel, alpha), 10.0f * scale, 0,
                  (tel.cruiseState != CruiseState::None) ? (2.0f * scale) : (1.0f * scale));

    const float fillFrac = std::clamp(static_cast<float>(tel.outputGas) / 255.0f, 0.0f, 1.0f);
    const int litSegments = static_cast<int>(std::ceil(fillFrac * static_cast<float>(kSegmentCount) - 0.001f));
    const float ghostFrac = std::clamp(tel.internalGas / 255.0f, 0.0f, 1.0f);
    const int ghostSegments = tel.isCoasting
        ? static_cast<int>(std::ceil(ghostFrac * static_cast<float>(kSegmentCount) - 0.001f))
        : 0;

    // 1.5 Hz pulse animation while in HoldLock (LOCK)
    float pulseMul = 1.0f;
    if (tel.cruiseState == CruiseState::HoldLock) {
        const float wave = 0.5f + 0.5f * std::sin(2.0f * kPi * 1.5f * GetElapsedSeconds());
        pulseMul = 0.55f + 0.45f * wave;
    }

    for (int i = 0; i < kSegmentCount; ++i) {
        const float segStartDeg = kStartDeg + static_cast<float>(i) * (kSegSweepDeg + kGapDeg);
        const float segEndDeg = segStartDeg + kSegSweepDeg;
        const float segStartRad = segStartDeg * kDegToRad;
        const float segEndRad = segEndDeg * kDegToRad;

        ImU32 segColor = ColorU32(55, 62, 71, alpha * 0.55f);
        if (i < litSegments) {
            const float gasAtSeg =
                (static_cast<float>(i) / static_cast<float>(kSegmentCount - 1)) * 255.0f;
            const ImVec4 c = EvaluateThrottleColor(gasAtSeg);
            segColor = ToU32(c, alpha * pulseMul);
        } else if (i < ghostSegments) {
            segColor = ToU32(kColCoast, alpha * 0.60f);
        }

        DrawArcSegment(draw, center, radius, segStartRad, segEndRad, segColor, segThickness, 6);
    }

    // Center numeric readout
    const std::string valText = FormatValue(tel.outputGas, cfg.units, false);
    const ImVec2 valSize = MeasureTextScaled(font, valFontSize, valText.c_str());
    DrawTextScaled(draw, font, valFontSize,
                   ImVec2(center.x - valSize.x * 0.5f, center.y - valSize.y * 0.55f),
                   ColorU32(240, 246, 252, alpha), valText.c_str());

    // Status badge below center readout
    const ImVec2 badgeSize = MeasureTextScaled(font, badgeFontSize, badge.text.c_str());
    const float bPadX = 7.0f * scale;
    const float bPadY = 2.0f * scale;
    const ImVec2 bMin(center.x - badgeSize.x * 0.5f - bPadX, center.y + 18.0f * scale);
    const ImVec2 bMax(center.x + badgeSize.x * 0.5f + bPadX, bMin.y + badgeSize.y + bPadY * 2.0f);
    draw->AddRectFilled(bMin, bMax, ToU32(badge.color, alpha * 0.92f), 3.0f * scale);
    DrawTextScaled(draw, font, badgeFontSize, ImVec2(bMin.x + bPadX, bMin.y + bPadY),
                   ColorU32(255, 255, 255, alpha), badge.text.c_str());

    return {pos, maxPos};
}

// Skin 3: Minimal Badge ([ 66% | COAST ])
OverlayBounds RenderMinimalBadge(
    ImDrawList* draw,
    const ConfigData& cfg,
    const GasTelemetry& tel,
    const StatusBadgeInfo& badge,
    float scale,
    float alpha
) {
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize() * scale * 1.15f;

    const std::string valText = FormatValue(tel.outputGas, cfg.units, false);
    const ImVec2 valSize = MeasureTextScaled(font, fontSize, valText.c_str());
    const ImVec2 badgeSize = MeasureTextScaled(font, fontSize, badge.text.c_str());

    const float padX = 12.0f * scale;
    const float padY = 7.0f * scale;
    const float dividerGap = 10.0f * scale;
    const float height = std::max(valSize.y, badgeSize.y) + padY * 2.0f;
    const float width = padX * 2.0f + valSize.x + dividerGap * 2.0f + badgeSize.x + 1.0f;

    const ImVec2 pos(cfg.positionX, cfg.positionY);
    const ImVec2 maxPos(pos.x + width, pos.y + height);

    draw->AddRectFilled(pos, maxPos, ColorU32(22, 27, 34, alpha * 0.88f), 8.0f * scale);
    draw->AddRect(pos, maxPos, ResolveBorderColor(tel, alpha), 8.0f * scale, 0,
                  (tel.cruiseState != CruiseState::None) ? (2.0f * scale) : (1.0f * scale));

    const float textY = pos.y + padY;
    DrawTextScaled(draw, font, fontSize, ImVec2(pos.x + padX, textY),
                   ColorU32(240, 246, 252, alpha), valText.c_str());

    const float divX = pos.x + padX + valSize.x + dividerGap;
    draw->AddLine(
        ImVec2(divX, pos.y + padY * 0.8f),
        ImVec2(divX, maxPos.y - padY * 0.8f),
        ColorU32(255, 255, 255, alpha * 0.28f),
        std::max(1.0f, 1.2f * scale)
    );

    DrawTextScaled(draw, font, fontSize, ImVec2(divX + dividerGap, textY),
                   ToU32(badge.color, alpha), badge.text.c_str());

    return {pos, maxPos};
}

void HandleDragAndDrop(ImDrawList* draw, const OverlayBounds& bounds, bool menuOpen) {
    if (!menuOpen) {
        g_isDragging = false;
        g_dragMoved = false;
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const bool hovered =
        mouse.x >= bounds.minPos.x && mouse.x <= bounds.maxPos.x &&
        mouse.y >= bounds.minPos.y && mouse.y <= bounds.maxPos.y;

    const bool blockedByMenu =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) || ImGui::IsAnyItemActive();

    if (!g_isDragging && hovered && !blockedByMenu && io.MouseClicked[0]) {
        g_isDragging = true;
        g_dragMoved = false;
        g_dragOffset = ImVec2(mouse.x - bounds.minPos.x, mouse.y - bounds.minPos.y);
    }

    if (g_isDragging) {
        if (io.MouseDown[0]) {
            const float maxX = std::max(0.0f, io.DisplaySize.x - 24.0f);
            const float maxY = std::max(0.0f, io.DisplaySize.y - 24.0f);
            const float nextX = std::clamp(mouse.x - g_dragOffset.x, 0.0f, maxX);
            const float nextY = std::clamp(mouse.y - g_dragOffset.y, 0.0f, maxY);

            ConfigManager::Instance().Update([&](ConfigData& target) {
                if (std::fabs(target.positionX - nextX) > 0.25f ||
                    std::fabs(target.positionY - nextY) > 0.25f) {
                    target.positionX = nextX;
                    target.positionY = nextY;
                    g_dragMoved = true;
                }
            });
        } else {
            g_isDragging = false;
            if (g_dragMoved) {
                g_dragMoved = false;
                (void)ConfigManager::Instance().SaveConfig();
            }
        }
    }

    // Visual drag guide while the trainer menu is open
    if (hovered || g_isDragging) {
        const ImU32 guideColor = g_isDragging ? ToU32(kColLock, 0.95f) : ColorU32(255, 255, 255, 0.55f);
        draw->AddRect(
            ImVec2(bounds.minPos.x - 2.0f, bounds.minPos.y - 2.0f),
            ImVec2(bounds.maxPos.x + 2.0f, bounds.maxPos.y + 2.0f),
            guideColor,
            4.0f,
            0,
            1.5f
        );
        const char* hint = g_isDragging ? "Dragging HUD..." : "Drag HUD to reposition";
        const ImFont* font = ImGui::GetFont();
        const float hintSize = ImGui::GetFontSize() * 0.85f;
        draw->AddText(
            const_cast<ImFont*>(font),
            hintSize,
            ImVec2(bounds.minPos.x, bounds.minPos.y - hintSize - 4.0f),
            guideColor,
            hint
        );
    }
}

}  // namespace

void Render() {
    if (InputHook::GetVehicleControlState() != VehicleControlState::Driver) {
        g_isDragging = false;
        g_dragMoved = false;
        return;
    }

    const ConfigData cfg = ConfigManager::Instance().GetSnapshot();
    if (!cfg.showOverlay) {
        g_isDragging = false;
        g_dragMoved = false;
        return;
    }

    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    if (draw == nullptr) {
        return;
    }

    const GasTelemetry tel = InputHook::GetStateMachine().GetTelemetry();
    const StatusBadgeInfo badge = ResolveStatusBadge(tel);
    const float scale = std::clamp(cfg.scale, 0.5f, 2.0f);
    const float alpha = std::clamp(cfg.alpha, 0.1f, 1.0f);

    OverlayBounds bounds{};
    switch (cfg.skin) {
        case OverlaySkin::LinearBar:
            bounds = RenderLinearBar(draw, cfg, tel, badge, scale, alpha);
            break;
        case OverlaySkin::DialGauge:
            bounds = RenderDialGauge(draw, cfg, tel, badge, scale, alpha);
            break;
        case OverlaySkin::RallyArc:
            bounds = RenderRallyArc(draw, cfg, tel, badge, scale, alpha);
            break;
        case OverlaySkin::MinimalBadge:
        default:
            bounds = RenderMinimalBadge(draw, cfg, tel, badge, scale, alpha);
            break;
    }

    HandleDragAndDrop(draw, bounds, TrainerMenu::IsMenuOpen());
}

}  // namespace SmoothGas::OverlaySkins
