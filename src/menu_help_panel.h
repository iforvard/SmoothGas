#pragma once

#include <string>

namespace SmoothGas::HelpPanel {

// Sets the description shown in the help panel (title + body). The trainer
// menu calls this each frame while it is open, resolving hover/focus priority
// itself. The panel restarts its auto-scroll whenever the content changes;
// identical content keeps the current scroll position.
void SetContent(const std::string& title, const std::string& body);

// Clears the content and resets the auto-scroll state. Called on menu
// open/close and screen changes so every fresh session starts at the top.
void Reset();

// Renders the semi-transparent rounded help panel to the LEFT of the trainer
// menu window. Intended to be called once per frame AFTER the trainer menu
// window has been rendered: the menu window's live position/size is queried
// via ImGui::FindWindowByName, and the panel is clamped to the screen edges
// so it never goes off-screen. Long descriptions auto-scroll smoothly
// (constant-speed ping-pong); the mouse wheel pauses auto-scroll and scrolls
// manually for a few seconds before resuming.
void Render();

}  // namespace SmoothGas::HelpPanel
