#pragma once
/// @file

namespace donner::editor::gui {

/// Starts the ImGui frames of one window.
class ImGuiFrameStarter {
public:
  /// Starts an ImGui frame. The caller has set the inputs of the frame, such as the frame time.
  void newFrame();
};

}  // namespace donner::editor::gui
