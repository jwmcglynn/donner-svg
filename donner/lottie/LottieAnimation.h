#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <variant>

#include "donner/base/RcString.h"
#include "donner/base/Vector2.h"
#include "donner/lottie/LottieError.h"
#include "donner/lottie/LottieLimits.h"

namespace donner::lottie {

struct AnimationData;
class Player;

/**
 * Immutable value-handle representing a parsed Lottie animation (`.json` or `.lottie`).
 *
 * Cheap to copy across threads and free of ECS, DOM, or renderer backend types.
 */
class Animation {
public:
  /// Result type returned by factory methods.
  using ParseResult = std::variant<Animation, LottieError>;

  /// Returns true when \p bytes start with a `.lottie` ZIP container signature.
  [[nodiscard]] static bool LooksLikeDotLottie(std::span<const std::uint8_t> bytes);

  /// Returns true when \p bytes look like UTF-8 JSON object text (skipping leading whitespace).
  [[nodiscard]] static bool LooksLikeLottieJson(std::span<const std::uint8_t> bytes);

  /**
   * Parse a Lottie JSON document from UTF-8 bytes.
   *
   * @param bytes Raw UTF-8 JSON bytes.
   * @param limits Resource limits applied during parsing and later rendering.
   * @return Parsed \ref Animation handle or \ref LottieError.
   */
  [[nodiscard]] static ParseResult FromJson(std::span<const std::uint8_t> bytes,
                                            const LottieLimits& limits = {});

  /**
   * Parse a Lottie JSON document from a string view.
   *
   * @param jsonText UTF-8 JSON text.
   * @param limits Resource limits applied during parsing and later rendering.
   * @return Parsed \ref Animation handle or \ref LottieError.
   */
  [[nodiscard]] static ParseResult FromJson(std::string_view jsonText,
                                            const LottieLimits& limits = {});

  /**
   * Parse a `.lottie` (dotLottie v1/v2) ZIP archive.
   *
   * @param bytes Raw `.lottie` archive bytes.
   * @param animationId Optional animation id; empty selects the manifest's default animation.
   * @param limits Resource limits applied during extraction, parsing, and rendering.
   * @return Parsed \ref Animation handle or \ref LottieError.
   */
  [[nodiscard]] static ParseResult FromDotLottie(std::span<const std::uint8_t> bytes,
                                                 std::string_view animationId = {},
                                                 const LottieLimits& limits = {});

  /**
   * Parse either a `.lottie` archive or a Lottie JSON document based on byte signatures.
   *
   * @param bytes Raw animation file bytes.
   * @param limits Resource limits applied during extraction, parsing, and rendering.
   * @return Parsed \ref Animation handle or \ref LottieError.
   */
  [[nodiscard]] static ParseResult FromBytes(std::span<const std::uint8_t> bytes,
                                             const LottieLimits& limits = {});

  /// Composition dimensions in logical Lottie units (`w`, `h`).
  [[nodiscard]] Vector2d size() const;
  /// Composition width in logical units.
  [[nodiscard]] double width() const;
  /// Composition height in logical units.
  [[nodiscard]] double height() const;
  /// Playback frame rate in frames per second (`fr`).
  [[nodiscard]] double frameRate() const;
  /// First frame of the composition (`ip`).
  [[nodiscard]] double inPoint() const;
  /// Exclusive end frame of the composition (`op`).
  [[nodiscard]] double outPoint() const;
  /// Total duration in seconds (`max(0, (op - ip) / fr)`).
  [[nodiscard]] double durationSeconds() const;
  /// Optional composition name (`nm`).
  [[nodiscard]] RcString name() const;
  /// Lottie format version string (`v`).
  [[nodiscard]] RcString version() const;
  /// Number of top-level layers in the composition.
  [[nodiscard]] std::size_t layerCount() const;
  /// Number of assets in the composition.
  [[nodiscard]] std::size_t assetCount() const;
  /// Conservative estimate of retained memory in bytes.
  [[nodiscard]] std::size_t retainedBytes() const;

private:
  friend class Player;

  explicit Animation(std::shared_ptr<const AnimationData> data);

  std::shared_ptr<const AnimationData> data_;
};

}  // namespace donner::lottie
