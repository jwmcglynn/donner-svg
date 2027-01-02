#include "donner/svg/renderer/geode/GeodeFramesInFlight.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace donner::geode {
namespace {

using testing::Eq;

TEST(GeodeFramesInFlight, CountsFramesUntilTheirSerialCompletes) {
  GeodeFramesInFlight frames;
  frames.frameSubmitted(3);
  frames.frameSubmitted(5);

  EXPECT_THAT(frames.count(/*completedSerial=*/2), Eq(2u));
  EXPECT_THAT(frames.count(/*completedSerial=*/3), Eq(1u));
  EXPECT_THAT(frames.count(/*completedSerial=*/9), Eq(0u));
}

TEST(GeodeFramesInFlight, IgnoresFramesThatSubmittedNothingNew) {
  GeodeFramesInFlight frames;
  frames.frameSubmitted(0);
  frames.frameSubmitted(4);
  frames.frameSubmitted(4);
  frames.frameSubmitted(2);

  EXPECT_THAT(frames.count(/*completedSerial=*/0), Eq(1u));
}

TEST(GeodeFramesInFlight, ClearForgetsPendingFrames) {
  GeodeFramesInFlight frames;
  frames.frameSubmitted(1);
  frames.frameSubmitted(2);
  frames.clear();

  EXPECT_THAT(frames.count(/*completedSerial=*/0), Eq(0u));
}

TEST(GeodeFramesInFlight, TracksAtMostTheBoundedNumberOfFrames) {
  GeodeFramesInFlight frames;
  for (uint64_t serial = 1; serial <= GeodeFramesInFlight::kMaxTrackedFrames + 10; ++serial) {
    frames.frameSubmitted(serial);
  }

  EXPECT_THAT(frames.count(/*completedSerial=*/0), Eq(GeodeFramesInFlight::kMaxTrackedFrames));
  EXPECT_THAT(frames.count(/*completedSerial=*/GeodeFramesInFlight::kMaxTrackedFrames + 9), Eq(1u));
}

}  // namespace
}  // namespace donner::geode
