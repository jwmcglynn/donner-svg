#pragma once
/// @file

#include <optional>

#include "donner/base/Box.h"
#include "donner/lottie/LottieAnimation.h"

namespace donner::svg {
class PreserveAspectRatio;
class RendererInterface;
}  // namespace donner::svg

namespace donner::lottie {

/**
 * Stateful playback handle for rendering an \ref Animation through Donner's
 * \ref svg::RendererInterface (TinySkia or Geode).
 *
 * Public headers remain free of ECS, DOM, and backend-specific types.
 */
class Player {
public:
  /**
   * Construct a player positioned at the animation's \ref Animation::inPoint.
   *
   * @param animation Immutable animation handle to play.
   */
  explicit Player(Animation animation);

  /// Returns the bound animation handle.
  [[nodiscard]] Animation animation() const { return animation_; }

  /// Sets playback time in seconds relative to the animation start.
  void setTimeSeconds(double seconds);
  /// Current playback time in seconds.
  [[nodiscard]] double timeSeconds() const { return timeSeconds_; }

  /// Sets playback position directly in Lottie composition frames.
  void setFrame(double frame);
  /// Current frame position in Lottie composition frames.
  [[nodiscard]] double currentFrame() const { return currentFrame_; }

  /// Sets whether playback loops continuously from `outPoint` back to `inPoint`.
  void setLoop(bool loop) { loop_ = loop; }
  /// Returns whether playback loops.
  [[nodiscard]] bool loop() const { return loop_; }

  /// Sets the playback speed multiplier (must be finite and non-negative; invalid values ignored).
  void setSpeed(double speed);
  /// Current playback speed multiplier.
  [[nodiscard]] double speed() const { return speed_; }

  /// Maps elapsed seconds to a Lottie frame coordinate honoring loop and speed.
  [[nodiscard]] double frameAtTime(double seconds) const;

  /// Total duration in seconds for one playback pass.
  [[nodiscard]] double durationSeconds() const { return animation_.durationSeconds(); }

  /// Returns true when non-looping playback has reached or passed the end of the composition.
  [[nodiscard]] bool isFinishedAt(double seconds) const;

  /**
   * Returns the next document timestamp (in seconds) when the animation needs redrawing, or
   * `std::nullopt` when static or finished.
   *
   * @param currentSeconds Current document clock time in seconds.
   */
  [[nodiscard]] std::optional<double> nextFrameTime(double currentSeconds) const;

  /**
   * Render the current frame into \p targetRect using default `xMidYMid meet` aspect preservation.
   *
   * @param renderer Active renderer backend (TinySkia or Geode).
   * @param targetRect Destination rectangle in the renderer's current coordinate space.
   * @return True if rendering completed within frame draw limits.
   */
  [[nodiscard]] bool render(svg::RendererInterface& renderer, const Box2d& targetRect) const;

  /**
   * Render the current frame into \p targetRect honoring \p preserveAspectRatio.
   *
   * @param renderer Active renderer backend (TinySkia or Geode).
   * @param targetRect Destination rectangle in the renderer's current coordinate space.
   * @param preserveAspectRatio Aspect ratio alignment and meet/slice policy.
   * @return True if rendering completed within frame draw limits.
   */
  [[nodiscard]] bool render(svg::RendererInterface& renderer, const Box2d& targetRect,
                            const svg::PreserveAspectRatio& preserveAspectRatio) const;

private:
  Animation animation_;
  double timeSeconds_ = 0.0;
  double currentFrame_ = 0.0;
  double speed_ = 1.0;
  bool loop_ = true;
};

}  // namespace donner::lottie
