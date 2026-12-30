#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace donner::editor::gui {

/// Starts the ImGui frames of one window, and counts clicks by the time when they arrived.
///
/// ImGui handles one press or release of a button in each frame, so clicks can wait in its input
/// queue. It compares the times of the frames that handle two presses. If these frames are slow, it
/// takes a double click for two single clicks. This class compares the frames in which the presses
/// were first seen, and raises the click count if they belong together.
class ImGuiFrameStarter {
public:
  /// Starts an ImGui frame. The caller has set the inputs of the frame, such as the frame time.
  /// After the call, `ImGuiIO` has the click counts that all widgets and tools of the frame read.
  void newFrame();

private:
  /// Number of mouse buttons that ImGui knows.
  static constexpr std::size_t kButtonCount = 5;

  /// A press that ImGui has not handled yet.
  struct WaitingPress {
    std::uint32_t eventId = 0;    ///< Id of the event in the input queue of ImGui.
    double arrivalSeconds = 0.0;  ///< ImGui time of the frame that saw the press first.
  };
  /// One time for each mouse button.
  using ButtonTimes = std::array<double, kButtonCount>;

  /// Notes the presses that are new in this frame.
  /// @return For each button, when the press that this frame handles arrived.
  ButtonTimes updateArrivals();

  std::vector<WaitingPress> waitingPresses_;
  /// When the last counted press of each button arrived.
  ButtonTimes lastArrivalSeconds_ = {};
};

}  // namespace donner::editor::gui
