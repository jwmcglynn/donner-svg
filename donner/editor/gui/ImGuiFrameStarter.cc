#include "donner/editor/gui/ImGuiFrameStarter.h"

#include <algorithm>
#include <array>
#include <utility>

#include "donner/editor/ImGuiInternalIncludes.h"

namespace donner::editor::gui {

namespace {

/// The last press of a button that ImGui counted.
struct CountedPress {
  double handledSeconds = 0.0;  ///< When ImGui handled it. Negative after a reset.
  ImVec2 position;              ///< Where the pointer was.
  int count = 0;                ///< The click count that it got.
};

bool IsPress(const ImGuiInputEvent& event) {
  return event.Type == ImGuiInputEventType_MouseButton && event.MouseButton.Down;
}

/// Whether a press belongs to the click before it. Uses the limits of ImGui.
bool ContinuesClick(const CountedPress& previous, double secondsBetweenArrivals,
                    const ImVec2& position) {
  const ImGuiIO& io = ImGui::GetIO();
  if (previous.handledSeconds < 0.0 || secondsBetweenArrivals >= io.MouseDoubleClickTime) {
    return false;
  }
  const float dx = position.x - previous.position.x;
  const float dy = position.y - previous.position.y;
  return dx * dx + dy * dy < io.MouseDoubleClickMaxDist * io.MouseDoubleClickMaxDist;
}

}  // namespace

void ImGuiFrameStarter::newFrame() {
  static_assert(kButtonCount == ImGuiMouseButton_COUNT);
  ImGuiIO& io = ImGui::GetIO();
  std::array<CountedPress, kButtonCount> previous;
  for (std::size_t button = 0; button < previous.size(); ++button) {
    previous[button] = {.handledSeconds = io.MouseClickedTime[button],
                        .position = io.MouseClickedPos[button],
                        .count = io.MouseClickedLastCount[button]};
  }

  ImGui::NewFrame();

  const ButtonTimes arrivals = updateArrivals();
  for (std::size_t button = 0; button < previous.size(); ++button) {
    if (!io.MouseClicked[button]) {
      continue;
    }
    if (ContinuesClick(previous[button], arrivals[button] - lastArrivalSeconds_[button],
                       io.MouseClickedPos[button])) {
      // INVARIANT: This never lowers a count. If ImGui continued the click, it has the same value.
      const int count = previous[button].count + 1;
      io.MouseClickedCount[button] = static_cast<ImU16>(count);
      io.MouseClickedLastCount[button] = static_cast<ImU16>(count);
      io.MouseDoubleClicked[button] = count == 2;
    }
    lastArrivalSeconds_[button] = arrivals[button];
  }
}

ImGuiFrameStarter::ButtonTimes ImGuiFrameStarter::updateArrivals() {
  const ImGuiContext& context = *ImGui::GetCurrentContext();
  const auto arrivalOf = [&](const ImGuiInputEvent& event) {
    const auto it = std::ranges::find(waitingPresses_, event.EventId, &WaitingPress::eventId);
    return it != waitingPresses_.end() ? it->arrivalSeconds : context.Time;
  };

  ButtonTimes handled;
  handled.fill(context.Time);
  for (const ImGuiInputEvent& event : context.InputEventsTrail) {
    if (IsPress(event)) {
      handled[static_cast<std::size_t>(event.MouseButton.Button)] = arrivalOf(event);
    }
  }

  std::vector<WaitingPress> stillWaiting;
  for (const ImGuiInputEvent& event : context.InputEventsQueue) {
    if (IsPress(event)) {
      stillWaiting.push_back({.eventId = event.EventId, .arrivalSeconds = arrivalOf(event)});
    }
  }
  waitingPresses_ = std::move(stillWaiting);
  return handled;
}

}  // namespace donner::editor::gui
