#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"

namespace donner::lottie {

/// RGB or RGBA normalized color in `[0, 1]`.
struct Color4d {
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  double a = 1.0;
};

/// Cubic Bézier contour in Lottie's relative tangent format.
struct BezierShape {
  std::vector<Vector2d> vertices;     //!< Anchor vertices (`v`).
  std::vector<Vector2d> inTangents;   //!< Relative incoming tangents (`i`).
  std::vector<Vector2d> outTangents;  //!< Relative outgoing tangents (`o`).
  bool closed = false;                //!< Whether the contour closes (`c`).
};

/// Single keyframe record retained for animation evaluation.
template <typename T>
struct Keyframe {
  double timeFrame = 0.0;      //!< Keyframe timestamp in composition frames (`t`).
  T startValue{};              //!< Start value (`s`).
  std::optional<T> endValue;   //!< Optional legacy end value (`e`).
  bool hold = false;           //!< Step interpolation when `h == 1`.
  Vector2d easeOut{0.0, 0.0};  //!< Cubic easing out handle (`o`).
  Vector2d easeIn{1.0, 1.0};   //!< Cubic easing in handle (`i`).
};

/// Static or keyframed Lottie property.
template <typename T>
struct Property {
  bool animated = false;
  T staticValue{};
  std::vector<Keyframe<T>> keyframes;

  /// Returns the initial value (static value, or first keyframe's start value).
  [[nodiscard]] const T& initialValue() const UTILS_LIFETIME_BOUND {
    if (animated && !keyframes.empty()) {
      return keyframes.front().startValue;
    }
    return staticValue;
  }
};

/// Transform component shared by layers and shape groups (`ks` / `tr`).
struct TransformProps {
  Property<Vector2d> anchor{{}, {0.0, 0.0}, {}};
  Property<Vector2d> position{{}, {0.0, 0.0}, {}};
  bool splitPosition = false;
  Property<double> positionX{{}, 0.0, {}};
  Property<double> positionY{{}, 0.0, {}};
  Property<Vector2d> scale{{}, {100.0, 100.0}, {}};
  Property<double> rotationDeg{{}, 0.0, {}};
  Property<double> opacityPercent{{}, 100.0, {}};
  Property<double> skewDeg{{}, 0.0, {}};
  Property<double> skewAxisDeg{{}, 0.0, {}};
};

/// Shape winding rule from Lottie `r` field.
enum class LottieFillRule : std::uint8_t {
  NonZero = 1,
  EvenOdd = 2,
};

/// Stream formatter for \ref LottieFillRule.
inline std::ostream& operator<<(std::ostream& os, LottieFillRule rule) {
  return os << (rule == LottieFillRule::EvenOdd ? "EvenOdd" : "NonZero");
}

/// Stroke line cap from Lottie `lc` field.
enum class LottieLineCap : std::uint8_t {
  Butt = 1,
  Round = 2,
  Square = 3,
};

/// Stream formatter for \ref LottieLineCap.
inline std::ostream& operator<<(std::ostream& os, LottieLineCap cap) {
  switch (cap) {
    case LottieLineCap::Butt: return os << "Butt";
    case LottieLineCap::Round: return os << "Round";
    case LottieLineCap::Square: return os << "Square";
  }
  return os << "Unknown";
}

/// Stroke line join from Lottie `lj` field.
enum class LottieLineJoin : std::uint8_t {
  Miter = 1,
  Round = 2,
  Bevel = 3,
};

/// Stream formatter for \ref LottieLineJoin.
inline std::ostream& operator<<(std::ostream& os, LottieLineJoin join) {
  switch (join) {
    case LottieLineJoin::Miter: return os << "Miter";
    case LottieLineJoin::Round: return os << "Round";
    case LottieLineJoin::Bevel: return os << "Bevel";
  }
  return os << "Unknown";
}

/// Single dash entry in a Lottie stroke (`d`).
struct DashItem {
  char type = 'd';  //!< `'d'` (dash), `'g'` (gap), or `'o'` (offset).
  Property<double> value;
};

struct ShapeRect {
  Property<Vector2d> position;
  Property<Vector2d> size;
  Property<double> roundness;
  int direction = 1;
};

struct ShapeEllipse {
  Property<Vector2d> position;
  Property<Vector2d> size;
  int direction = 1;
};

struct ShapePolyStar {
  int starType = 1;  //!< 1 = star, 2 = polygon.
  Property<double> points{{}, 5.0, {}};
  Property<Vector2d> position;
  Property<double> rotationDeg;
  Property<double> innerRadius;
  Property<double> outerRadius{{}, 50.0, {}};
  Property<double> innerRoundness;
  Property<double> outerRoundness;
  int direction = 1;
};

struct ShapePath {
  Property<BezierShape> path;
  int direction = 1;
};

struct ShapeFill {
  Property<Color4d> color;
  Property<double> opacityPercent{{}, 100.0, {}};
  LottieFillRule fillRule = LottieFillRule::NonZero;
  bool hidden = false;
};

struct ShapeStroke {
  Property<Color4d> color;
  Property<double> opacityPercent{{}, 100.0, {}};
  Property<double> width{{}, 1.0, {}};
  LottieLineCap lineCap = LottieLineCap::Round;
  LottieLineJoin lineJoin = LottieLineJoin::Round;
  double miterLimit = 4.0;
  std::vector<DashItem> dashes;
  bool hidden = false;
};

struct ShapeGroup;

using ShapeItem = std::variant<ShapeRect, ShapeEllipse, ShapePolyStar, ShapePath, ShapeFill,
                               ShapeStroke, std::unique_ptr<ShapeGroup>>;

struct ShapeGroup {
  std::string name;
  bool hidden = false;
  std::vector<ShapeItem> items;
  TransformProps transform;
};

/// Supported layer kinds.
enum class LayerType : std::uint8_t {
  Precomp = 0,
  Solid = 1,
  Image = 2,
  Null = 3,
  Shape = 4,
  Text = 5,
  Unsupported = 255,
};

/// Stream formatter for \ref LayerType.
inline std::ostream& operator<<(std::ostream& os, LayerType type) {
  switch (type) {
    case LayerType::Precomp: return os << "Precomp";
    case LayerType::Solid: return os << "Solid";
    case LayerType::Image: return os << "Image";
    case LayerType::Null: return os << "Null";
    case LayerType::Shape: return os << "Shape";
    case LayerType::Text: return os << "Text";
    case LayerType::Unsupported: return os << "Unsupported";
  }
  return os << "Unknown";
}

struct Layer {
  int index = 0;
  std::optional<int> parentIndex;
  LayerType type = LayerType::Unsupported;
  std::string name;
  bool hidden = false;
  double inPoint = 0.0;
  double outPoint = 0.0;
  double startTime = 0.0;
  double timeStretch = 1.0;
  TransformProps transform;

  double solidWidth = 0.0;   //!< Solid layer width (`sw`).
  double solidHeight = 0.0;  //!< Solid layer height (`sh`).
  Color4d solidColor;        //!< Solid layer color (`sc`).

  std::vector<ShapeItem> shapes;  //!< Shape layer items (`shapes`).

  std::string refId;  //!< Precomp or image asset reference (`refId`).
};

struct Asset {
  std::string id;
  bool isPrecomp = false;
  double width = 0.0;
  double height = 0.0;
  std::vector<Layer> layers;
};

/// Internal immutable parsed Lottie composition.
struct AnimationData {
  RcString version;
  RcString name;
  double width = 0.0;
  double height = 0.0;
  double frameRate = 60.0;
  double inPoint = 0.0;
  double outPoint = 0.0;
  std::vector<Layer> layers;
  std::unordered_map<int, std::size_t> layerIndexToSlot;
  std::vector<Asset> assets;
  std::size_t retainedBytes = 0;
  std::size_t maxVerticesPerShape = 8192u;
  std::size_t maxDrawCallsPerFrame = 8192u;
};

}  // namespace donner::lottie
