#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

#include "donner/base/Box.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Vector2.h"

namespace donner::svg {
class RendererInterface;
}  // namespace donner::svg

namespace donner::svg::components {

/**
 * Type-erased runtime handle for a parsed Lottie animation attached to an `<image>` element.
 *
 * Keeps `//donner/svg/components/resources` and `//donner/svg/renderer:renderer_driver` decoupled
 * from the opt-in `//donner/lottie` target when Lottie support is compiled out.
 */
class LottieImageInstance {
public:
  virtual ~LottieImageInstance() = default;

  /// Intrinsic composition dimensions in composition units.
  virtual Vector2d size() const = 0;
  /// Single-pass duration in seconds.
  virtual double durationSeconds() const = 0;
  /// Composition frame rate in frames per second.
  virtual double frameRate() const = 0;
  /// Composition start frame.
  virtual double inPoint() const = 0;
  /// Exclusive composition end frame.
  virtual double outPoint() const = 0;
  /// Maps elapsed document seconds to a Lottie frame coordinate.
  virtual double frameAtTime(double seconds) const = 0;
  /// Next strictly future document timestamp in seconds requiring a redraw, or `std::nullopt`.
  virtual std::optional<double> nextFrameTime(double seconds) const = 0;
  /// Approximate retained memory footprint in bytes for document-family budget accounting.
  virtual std::size_t retainedBytes() const = 0;

  /**
   * Render the animation frame at \p seconds into \p targetRect (composition coordinate box).
   *
   * @param renderer Active renderer backend (TinySkia or Geode).
   * @param targetRect Destination rectangle in the renderer's current coordinate space.
   * @param seconds Document clock time in seconds.
   * @return True if rendering completed within configured draw limits.
   */
  virtual bool render(RendererInterface& renderer, const Box2d& targetRect,
                      double seconds) const = 0;
};

/// Result of a \ref LottieParseCallback.
struct LottieParseResult {
  std::shared_ptr<const LottieImageInstance> animation;  //!< Parsed animation, or null on failure.
  bool refusedByLimit = false;  //!< Whether a limit is the reason that there is no animation.
};

/**
 * Callback that parses raw Lottie JSON or `.lottie` ZIP bytes into a \ref LottieImageInstance.
 *
 * @param bytes Raw input bytes.
 * @param maxRetainedBytes Maximum retained memory budget allowed for the parsed animation.
 * @param warningSink Sink receiving parse or limit diagnostics.
 * @return Parsed animation instance, or why there is none.
 */
using LottieParseCallback =
    std::function<LottieParseResult(std::span<const std::uint8_t> bytes,
                                    std::size_t maxRetainedBytes, ParseWarningSink& warningSink)>;

}  // namespace donner::svg::components
