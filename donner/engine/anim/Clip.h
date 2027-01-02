#pragma once
/// @file

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/css/Color.h"
#include "donner/engine/anim/Curve.h"

namespace donner::engine {

/// Decomposed 2D local transform (translation, rotation in radians, non-uniform scale).
struct Transform2DValue {
  /// Bitmask of channels authored on a \ref Transform2DValue sample.
  enum ChannelMask : std::uint8_t {
    kNone = 0u,
    kPosX = 1u << 0u,
    kPosY = 1u << 1u,
    kRotation = 1u << 2u,
    kScaleX = 1u << 3u,
    kScaleY = 1u << 4u,
    kAll = kPosX | kPosY | kRotation | kScaleX | kScaleY,
  };

  Vector2d position = Vector2d::Zero();  ///< Local translation.
  double rotationRadians = 0.0;          ///< Local rotation in radians.
  Vector2d scale{1.0, 1.0};              ///< Local scale.
  std::uint8_t authoredChannels = kAll;  ///< Bitmask of channels present in this sample.

  /// Builds the `parentFromLocal` affine transform: `Scale -> Rotate -> Translate`.
  [[nodiscard]] Transform2d toParentFromLocal() const;

  /// Linearly blends \p a and \p b by \p weight in `[0, 1]`, using shortest-arc rotation.
  [[nodiscard]] static Transform2DValue Blend(const Transform2DValue& a, const Transform2DValue& b,
                                              double weight);

  /// Equality operator.
  bool operator==(const Transform2DValue& other) const = default;
};

/// Normalized RGBA color value with channels in `[0, 1]`.
struct ColorValue {
  double r = 1.0;  ///< Red in `[0, 1]`.
  double g = 1.0;  ///< Green in `[0, 1]`.
  double b = 1.0;  ///< Blue in `[0, 1]`.
  double a = 1.0;  ///< Alpha in `[0, 1]`.

  /// Converts to an 8-bit \ref css::RGBA color.
  [[nodiscard]] css::RGBA toRgba() const;

  /// Formats as `#rrggbb` (when opaque) or `#rrggbbaa`.
  [[nodiscard]] std::string toHexString() const;

  /// Creates a \ref ColorValue from an 8-bit \ref css::RGBA color.
  [[nodiscard]] static ColorValue FromRgba(const css::RGBA& rgba);

  /// Linearly interpolates \p a and \p b by \p weight in `[0, 1]`.
  [[nodiscard]] static ColorValue Blend(const ColorValue& a, const ColorValue& b, double weight);

  /// Equality operator.
  bool operator==(const ColorValue& other) const = default;
};

/// One key on a discrete visibility track.
struct VisibilityKey {
  double time = 0.0;    ///< Time in seconds.
  bool visible = true;  ///< Whether the target is visible from `time` onward.

  /// Equality operator.
  bool operator==(const VisibilityKey& other) const = default;
};

/// One key on a discrete sprite or slot-option track.
struct SpriteKey {
  double time = 0.0;     ///< Time in seconds.
  std::string spriteId;  ///< Element or slot option ID active from `time` onward.

  /// Equality operator.
  bool operator==(const SpriteKey& other) const = default;
};

/// One key on a discrete draw-order track.
struct DrawOrderKey {
  double time = 0.0;                    ///< Time in seconds.
  std::vector<std::string> elementIds;  ///< Back-to-front sibling element IDs.

  /// Equality operator.
  bool operator==(const DrawOrderKey& other) const = default;
};

/// Track animating a target's 2D transform channels.
struct TransformTrack {
  std::string target;  ///< Bone, element, or constraint target ID.
  Curve posX;          ///< Optional X position curve.
  Curve posY;          ///< Optional Y position curve.
  Curve rotation;      ///< Optional rotation curve in radians.
  Curve scaleX;        ///< Optional X scale curve.
  Curve scaleY;        ///< Optional Y scale curve.
};

/// Track animating a single scalar property (opacity or any custom numeric channel).
struct FloatTrack {
  std::string target;    ///< Target ID (element, bone, or parameter).
  std::string property;  ///< Property name (empty for opacity tracks).
  Curve curve;           ///< Value curve.
};

/// Track animating an RGBA color on a target property or color variable.
struct ColorTrack {
  std::string target;    ///< Target element ID or color variable name.
  std::string property;  ///< Property name (e.g. `"fill"`, `"stroke"`, or `"var"`).
  Curve r;               ///< Red channel curve in `[0, 1]`.
  Curve g;               ///< Green channel curve in `[0, 1]`.
  Curve b;               ///< Blue channel curve in `[0, 1]`.
  Curve a;               ///< Alpha channel curve in `[0, 1]` (defaults to 1 when empty).
};

/// Track switching visibility discretely over time.
struct VisibilityTrack {
  std::string target;               ///< Target element ID.
  std::vector<VisibilityKey> keys;  ///< Sorted keys.
};

/// Track switching a sprite or slot option discretely over time.
struct SpriteTrack {
  std::string target;           ///< Target slot or sprite container ID.
  std::vector<SpriteKey> keys;  ///< Sorted keys.
};

/// A named moment in a clip with an optional 2D registration point and string payload.
struct ClipEvent {
  std::string name;                   ///< Event identifier.
  double time = 0.0;                  ///< Trigger time in seconds from clip start.
  Vector2d point = Vector2d::Zero();  ///< Optional 2D registration point in rig coordinates.
  std::string payload;                ///< Optional event payload text.

  /// Equality operator.
  bool operator==(const ClipEvent& other) const = default;
};

/// Evaluated values sampled from a \ref Clip or blended \ref Animator pose.
struct ClipSample {
  /// Transform samples keyed by target ID.
  std::map<std::string, Transform2DValue, std::less<>> transforms;
  /// Opacity samples in `[0, 1]` keyed by target ID.
  std::map<std::string, double, std::less<>> opacities;
  /// Visibility samples keyed by target ID.
  std::map<std::string, bool, std::less<>> visibilities;
  /// Active sprite/slot option IDs keyed by target/slot ID.
  std::map<std::string, std::string, std::less<>> sprites;
  /// Color samples keyed by `"target"` (if property is empty) or `"target:property"`.
  std::map<std::string, ColorValue, std::less<>> colors;
  /// Arbitrary numeric samples keyed by `"target"` (if property is empty) or `"target:property"`.
  std::map<std::string, double, std::less<>> numbers;
  /// Optional back-to-front draw order override for this pose.
  std::vector<std::string> drawOrder;
};

/// Builds a canonical key combining \p target and optional \p property.
[[nodiscard]] std::string MakeChannelKey(std::string_view target, std::string_view property);

/// Extracts the target portion before any `':'` separator from a channel key.
[[nodiscard]] std::string_view TargetFromChannelKey(std::string_view channelKey);

/// Blends \p base and \p overlay by \p weight in `[0, 1]`, optionally restricting overlay writes to
/// targets present in \p allowedTargets.
[[nodiscard]] ClipSample BlendClipSamples(
    const ClipSample& base, const ClipSample& overlay, double weight,
    const std::set<std::string, std::less<>>* allowedTargets = nullptr);

/// Applies \p additive onto \p base scaled by \p weight (for additive animator layers), optionally
/// restricting writes to targets in \p allowedTargets.
[[nodiscard]] ClipSample AddClipSamples(
    const ClipSample& base, const ClipSample& additive, double weight,
    const std::set<std::string, std::less<>>* allowedTargets = nullptr);

/// A named animation clip containing typed tracks and timed events.
struct Clip {
  std::string name;                               ///< Clip name.
  double duration = 0.0;                          ///< Authored clip duration in seconds (0 = auto).
  bool loop = false;                              ///< Whether the clip repeats past its duration.
  std::vector<TransformTrack> transformTracks;    ///< Transform tracks.
  std::vector<FloatTrack> opacityTracks;          ///< Opacity tracks.
  std::vector<VisibilityTrack> visibilityTracks;  ///< Visibility tracks.
  std::vector<SpriteTrack> spriteTracks;          ///< Sprite / slot tracks.
  std::vector<ColorTrack> colorTracks;            ///< Color tracks.
  std::vector<FloatTrack> numberTracks;           ///< Arbitrary numeric property tracks.
  std::vector<DrawOrderKey> drawOrderKeys;        ///< Draw-order keys.
  std::vector<ClipEvent> events;                  ///< Timed events (sorted by time).

  /// Returns `duration` if positive, otherwise the largest key or event timestamp in the clip.
  [[nodiscard]] double effectiveDuration() const;

  /// Samples all tracks at \p time seconds. Looping clips wrap `time` into `[0, duration)`.
  [[nodiscard]] ClipSample sample(double time) const;

  /// Appends pointers to all events in `(from, to]` (or `[from, to]` when \p includeFrom is true),
  /// preserving chronological order.
  void collectEvents(double from, double to, bool includeFrom,
                     std::vector<const ClipEvent*>& out) const;

  /// Sorts discrete keys and events in ascending time order.
  void sortDiscreteData();
};

}  // namespace donner::engine
