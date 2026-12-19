#pragma once

namespace SmoothGas::OverlaySkins {

// Renders the active throttle indicator HUD skin via ImGui::GetBackgroundDrawList().
// Supports all 4 skins (Linear Bar, Dial Gauge, Rally Arc, Minimal Badge),
// English-only status badges, and mouse drag-and-drop repositioning while the
// trainer menu is open.
//
// Intended to be called once per frame between ImGui::NewFrame() and ImGui::Render().
void Render();

}  // namespace SmoothGas::OverlaySkins
