#include "donner/editor/gui/ImGuiFrameStarter.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cfloat>
#include <iterator>
#include <vector>

#include "donner/editor/ImGuiInternalIncludes.h"

namespace donner::editor::gui {
namespace {

constexpr float kFastFrameSeconds = 1.0f / 60.0f;
/// Two presses of one button need two frames more than one, so they are 0.4 s apart when ImGui
/// handles them. That is longer than the double click time of the tests.
constexpr float kSlowFrameSeconds = 0.2f;
constexpr float kDoubleClickSeconds = 0.3f;

constexpr ImVec2 kHere(100.0f, 80.0f);
constexpr ImVec2 kElsewhere(200.0f, 80.0f);

/// Queues clicks in a bare ImGui context and handles them in frames of a given length, so that the
/// speed of the host does not matter.
class ImGuiFrameStarterTest : public testing::Test {
protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.MouseDoubleClickTime = kDoubleClickSeconds;
    io.Fonts->Build();
  }

  void TearDown() override { ImGui::DestroyContext(context_); }

  static void QueueClick(ImVec2 position, ImGuiMouseButton button = ImGuiMouseButton_Left) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(position.x, position.y);
    io.AddMouseButtonEvent(button, true);
    io.AddMouseButtonEvent(button, false);
  }

  /// Runs frames until ImGui has handled all queued input. Each frame handles at least one event.
  /// @return The click count of each press of \p button.
  std::vector<int> handleQueue(float frameSeconds,
                               ImGuiMouseButton button = ImGuiMouseButton_Left) {
    std::vector<int> counts;
    while (context_->InputEventsQueue.Size > 0) {
      ImGui::GetIO().DeltaTime = frameSeconds;
      starter_.newFrame();
      if (const int count = ImGui::GetMouseClickedCount(button); count > 0) {
        counts.push_back(count);
        EXPECT_EQ(ImGui::GetIO().MouseDoubleClicked[button], count == 2);
      }
      ImGui::EndFrame();
    }
    return counts;
  }

  ImGuiContext* context_ = nullptr;
  ImGuiFrameStarter starter_;
};

TEST_F(ImGuiFrameStarterTest, TwoQueuedClicksOnSlowFramesCountToTwo) {
  QueueClick(kHere);
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds), testing::ElementsAre(1, 2));
}

TEST_F(ImGuiFrameStarterTest, ThreeQueuedClicksOnSlowFramesCountToThree) {
  QueueClick(kHere);
  QueueClick(kHere);
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds), testing::ElementsAre(1, 2, 3));
}

TEST_F(ImGuiFrameStarterTest, TwoQueuedClicksOnFastFramesCountToTwo) {
  QueueClick(kHere);
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kFastFrameSeconds), testing::ElementsAre(1, 2));
}

TEST_F(ImGuiFrameStarterTest, ThreeClicksOnFastFramesCountToThree) {
  std::vector<int> counts;
  for (int click = 0; click < 3; ++click) {
    QueueClick(kHere);
    std::ranges::copy(handleQueue(kFastFrameSeconds), std::back_inserter(counts));
  }
  EXPECT_THAT(counts, testing::ElementsAre(1, 2, 3));
}

TEST_F(ImGuiFrameStarterTest, QueuedClicksAtDifferentPlacesStaySingle) {
  QueueClick(kHere);
  QueueClick(kElsewhere);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds), testing::ElementsAre(1, 1));
}

TEST_F(ImGuiFrameStarterTest, ClicksFarApartInTimeStaySingleOnSlowFrames) {
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds), testing::ElementsAre(1));
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds), testing::ElementsAre(1));
}

TEST_F(ImGuiFrameStarterTest, ClicksOfDifferentButtonsStaySingle) {
  QueueClick(kHere, ImGuiMouseButton_Right);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds, ImGuiMouseButton_Right), testing::ElementsAre(1));
  QueueClick(kHere, ImGuiMouseButton_Left);
  QueueClick(kHere, ImGuiMouseButton_Right);
  EXPECT_THAT(handleQueue(kSlowFrameSeconds, ImGuiMouseButton_Right), testing::ElementsAre(1));
}

TEST_F(ImGuiFrameStarterTest, ClickAfterAResetOfTheClickTimeIsSingle) {
  constexpr float kFrameSeconds = 0.1f;
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kFrameSeconds), testing::ElementsAre(1));
  ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Left] = -DBL_MAX;
  QueueClick(kHere);
  EXPECT_THAT(handleQueue(kFrameSeconds), testing::ElementsAre(1));
}

}  // namespace
}  // namespace donner::editor::gui
