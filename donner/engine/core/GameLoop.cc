#include "donner/engine/core/GameLoop.h"

#include <algorithm>
#include <cmath>

namespace donner::engine {
namespace {

GameLoopOptions Sanitize(GameLoopOptions options) {
  const GameLoopOptions defaults;
  if (!std::isfinite(options.stepSeconds) || options.stepSeconds <= 0.0) {
    options.stepSeconds = defaults.stepSeconds;
  }
  if (options.maxStepsPerFrame < 1) {
    options.maxStepsPerFrame = defaults.maxStepsPerFrame;
  }
  if (!std::isfinite(options.maxTimeScale) || options.maxTimeScale < 0.0) {
    options.maxTimeScale = defaults.maxTimeScale;
  }
  return options;
}

}  // namespace

GameLoop::GameLoop(GameLoopOptions options) : options_(Sanitize(options)) {}

FrameTiming GameLoop::advance(double elapsedSeconds) {
  FrameTiming timing;
  timing.firstStep = stepCount_;

  if (paused_) {
    if (pendingSingleSteps_ > 0) {
      --pendingSingleSteps_;
      timing.steps = 1;
      ++stepCount_;
    }
    timing.interpolation = accumulatorSeconds_ / options_.stepSeconds;
    return timing;
  }

  if (std::isfinite(elapsedSeconds) && elapsedSeconds > 0.0) {
    const double scaled = elapsedSeconds * timeScale_;
    accumulatorSeconds_ += scaled;
  }

  // Snap rounding shortfalls within a few ULPs so exact multiples (such as 60 Hz frames) do not
  // stall one ULP below a step boundary.
  const double stepTolerance = options_.stepSeconds * 1e-12;
  const double dueSteps = std::floor((accumulatorSeconds_ + stepTolerance) / options_.stepSeconds);
  int steps = 0;
  if (dueSteps >= static_cast<double>(options_.maxStepsPerFrame)) {
    steps = options_.maxStepsPerFrame;
    double kept = std::fmod(accumulatorSeconds_, options_.stepSeconds);
    if (kept + stepTolerance >= options_.stepSeconds) {
      kept = 0.0;
    }
    timing.droppedSeconds =
        std::max(0.0, accumulatorSeconds_ - kept - steps * options_.stepSeconds);
    accumulatorSeconds_ = kept;
  } else {
    steps = static_cast<int>(dueSteps);
    const double consumed = steps * options_.stepSeconds;
    accumulatorSeconds_ = std::max(0.0, accumulatorSeconds_ - consumed);
  }
  accumulatorSeconds_ = std::clamp(accumulatorSeconds_, 0.0, options_.stepSeconds);
  if (accumulatorSeconds_ + stepTolerance >= options_.stepSeconds) {
    accumulatorSeconds_ = 0.0;
  }

  timing.steps = steps;
  stepCount_ += static_cast<uint64_t>(steps);
  timing.interpolation = accumulatorSeconds_ / options_.stepSeconds;
  return timing;
}

void GameLoop::setPaused(bool paused) {
  paused_ = paused;
  if (!paused) {
    pendingSingleSteps_ = 0;
  }
}

void GameLoop::singleStep() {
  if (paused_) {
    ++pendingSingleSteps_;
  }
}

void GameLoop::setTimeScale(double scale) {
  if (!std::isfinite(scale)) {
    return;
  }
  timeScale_ = std::clamp(scale, 0.0, options_.maxTimeScale);
}

double GameLoop::simulatedSeconds() const {
  return static_cast<double>(stepCount_) * options_.stepSeconds;
}

void GameLoop::reset() {
  accumulatorSeconds_ = 0.0;
  stepCount_ = 0;
  pendingSingleSteps_ = 0;
}

}  // namespace donner::engine
