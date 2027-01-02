#include "donner/engine/core/GameLoop.h"

#include <gtest/gtest.h>

#include <limits>

namespace donner::engine {

TEST(GameLoopTest, RunsWholeStepsAndCarriesRemainder) {
  GameLoop loop(GameLoopOptions{.stepSeconds = 0.25});
  FrameTiming frame = loop.advance(0.6);
  EXPECT_EQ(frame.firstStep, 0u);
  EXPECT_EQ(frame.steps, 2);
  EXPECT_NEAR(frame.interpolation, 0.4, 1e-9);

  frame = loop.advance(0.15);
  EXPECT_EQ(frame.firstStep, 2u);
  EXPECT_EQ(frame.steps, 1);
  EXPECT_NEAR(frame.interpolation, 0.0, 1e-9);
  EXPECT_EQ(loop.stepCount(), 3u);
  EXPECT_DOUBLE_EQ(loop.simulatedSeconds(), 0.75);
}

TEST(GameLoopTest, SixtyHertzForOneSecond) {
  GameLoop loop;
  int steps = 0;
  for (int i = 0; i < 144; ++i) {
    steps += loop.advance(1.0 / 144.0).steps;
  }
  EXPECT_GE(steps, 59);
  EXPECT_LE(steps, 60);
}

TEST(GameLoopTest, LimitsStepsPerFrameAndDropsTheRest) {
  GameLoop loop(GameLoopOptions{.stepSeconds = 0.1, .maxStepsPerFrame = 3});
  const FrameTiming frame = loop.advance(1.05);
  EXPECT_EQ(frame.steps, 3);
  EXPECT_NEAR(frame.droppedSeconds, 0.7, 1e-9);
  EXPECT_NEAR(frame.interpolation, 0.5, 1e-9);
}

TEST(GameLoopTest, PauseStopsTimeAndSingleStepRunsOne) {
  GameLoop loop(GameLoopOptions{.stepSeconds = 0.1});
  loop.advance(0.05);
  loop.setPaused(true);
  EXPECT_TRUE(loop.paused());
  EXPECT_EQ(loop.advance(10.0).steps, 0);

  loop.singleStep();
  loop.singleStep();
  FrameTiming frame = loop.advance(0.0);
  EXPECT_EQ(frame.steps, 1);
  EXPECT_EQ(frame.firstStep, 0u);
  EXPECT_EQ(loop.advance(0.0).steps, 1);
  EXPECT_EQ(loop.advance(0.0).steps, 0);

  loop.setPaused(false);
  frame = loop.advance(0.05);
  EXPECT_EQ(frame.steps, 1);
  EXPECT_EQ(frame.firstStep, 2u);
}

TEST(GameLoopTest, SingleStepIgnoredWhileRunning) {
  GameLoop loop(GameLoopOptions{.stepSeconds = 0.1});
  loop.singleStep();
  EXPECT_EQ(loop.advance(0.0).steps, 0);
}

TEST(GameLoopTest, TimeScale) {
  GameLoop loop(GameLoopOptions{.stepSeconds = 0.1, .maxStepsPerFrame = 100});
  loop.setTimeScale(0.5);
  EXPECT_EQ(loop.advance(0.4).steps, 2);
  loop.setTimeScale(2.0);
  EXPECT_EQ(loop.advance(0.4).steps, 8);
  loop.setTimeScale(0.0);
  EXPECT_EQ(loop.advance(5.0).steps, 0);
  loop.setTimeScale(1000.0);
  EXPECT_DOUBLE_EQ(loop.timeScale(), 16.0);
  loop.setTimeScale(-1.0);
  EXPECT_DOUBLE_EQ(loop.timeScale(), 0.0);
  loop.setTimeScale(std::numeric_limits<double>::quiet_NaN());
  EXPECT_DOUBLE_EQ(loop.timeScale(), 0.0);
}

TEST(GameLoopTest, BadInputsAreHarmless) {
  GameLoop loop(GameLoopOptions{.stepSeconds = -1.0, .maxStepsPerFrame = 0});
  EXPECT_DOUBLE_EQ(loop.stepSeconds(), 1.0 / 60.0);
  EXPECT_EQ(loop.advance(-5.0).steps, 0);
  EXPECT_EQ(loop.advance(std::numeric_limits<double>::infinity()).steps, 0);
  EXPECT_EQ(loop.advance(std::numeric_limits<double>::quiet_NaN()).steps, 0);
  EXPECT_EQ(loop.stepCount(), 0u);
}

TEST(GameLoopTest, Reset) {
  GameLoop loop(GameLoopOptions{.stepSeconds = 0.1});
  loop.advance(0.35);
  loop.reset();
  EXPECT_EQ(loop.stepCount(), 0u);
  EXPECT_EQ(loop.advance(0.05).steps, 0);
}

}  // namespace donner::engine
