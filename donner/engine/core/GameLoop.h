#pragma once
/// @file
/// Fixed-step simulation clock with variable-rate drawing.

#include <cstdint>

namespace donner::engine {

/// Options for \ref GameLoop.
struct GameLoopOptions {
  /// Length of one simulation step in seconds. Default: 60 steps per second.
  double stepSeconds = 1.0 / 60.0;
  /// Most steps run for one drawn frame. Time beyond that is dropped, so a long stall never
  /// causes a burst of catch-up steps.
  int maxStepsPerFrame = 8;
  /// Largest accepted time scale; \ref GameLoop::setTimeScale clamps to `[0, maxTimeScale]`.
  double maxTimeScale = 16.0;
};

/// What to do for one drawn frame, returned by \ref GameLoop::advance.
struct FrameTiming {
  /// Index of the first step to run this frame. Steps are numbered from zero.
  uint64_t firstStep = 0;
  /// Number of fixed steps to run this frame, in order `firstStep .. firstStep + steps - 1`.
  int steps = 0;
  /// Fraction of a step, in `[0, 1)`, that has elapsed since the last step. Draw with the state
  /// interpolated this far from the previous step toward the current one.
  double interpolation = 0.0;
  /// Simulated seconds discarded this frame because \ref GameLoopOptions::maxStepsPerFrame was
  /// reached.
  double droppedSeconds = 0.0;
};

/**
 * Turns wall-clock frame times into a whole number of fixed simulation steps.
 *
 * The loop only counts; the caller runs the steps, so the simulation never depends on how often
 * frames are drawn:
 *
 * ```
 * GameLoop loop;
 * while (running) {
 *   const FrameTiming frame = loop.advance(secondsSinceLastFrame);
 *   for (int i = 0; i < frame.steps; ++i) {
 *     simulation.step(frame.firstStep + i, loop.stepSeconds());
 *   }
 *   draw(frame.interpolation);
 * }
 * ```
 *
 * While paused no steps run, except one per call to \ref singleStep.
 */
class GameLoop {
public:
  /**
   * Creates a loop. Invalid options (non-positive or non-finite step, fewer than one step per
   * frame) are replaced by the defaults.
   *
   * @param options Step length and limits.
   */
  explicit GameLoop(GameLoopOptions options = {});

  /**
   * Accounts for the wall-clock time since the last frame and returns the steps to run.
   *
   * @param elapsedSeconds Real seconds since the previous call. Negative or non-finite values
   *   count as zero.
   */
  FrameTiming advance(double elapsedSeconds);

  /**
   * Pauses or resumes. Pausing keeps the partial step that has accumulated; no time accumulates
   * while paused.
   *
   * @param paused True to pause.
   */
  void setPaused(bool paused);

  /// True while paused.
  bool paused() const { return paused_; }

  /// While paused, makes the next \ref advance run exactly one step. Has no effect while running.
  void singleStep();

  /**
   * Sets how fast simulated time runs relative to real time: 1 is normal, 0.25 is slow motion.
   *
   * @param scale Time scale, clamped to `[0, maxTimeScale]`; non-finite values are ignored.
   */
  void setTimeScale(double scale);

  /// The current time scale.
  double timeScale() const { return timeScale_; }

  /// Length of one step in seconds.
  double stepSeconds() const { return options_.stepSeconds; }

  /// Number of steps handed out so far; also the index of the next step.
  uint64_t stepCount() const { return stepCount_; }

  /// Simulated seconds so far: `stepCount() * stepSeconds()`.
  double simulatedSeconds() const;

  /// Forgets accumulated partial time and restarts step numbering at zero.
  void reset();

private:
  GameLoopOptions options_;
  double accumulatorSeconds_ = 0.0;
  double timeScale_ = 1.0;
  uint64_t stepCount_ = 0;
  int pendingSingleSteps_ = 0;
  bool paused_ = false;
};

}  // namespace donner::engine
