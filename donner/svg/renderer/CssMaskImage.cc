#include "donner/svg/renderer/CssMaskImage.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <span>
#include <utility>

#include "donner/base/Length.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/core/CssTransform.h"
#include "donner/svg/properties/MaskLayers.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/PaintLoss.h"

namespace donner::svg {
namespace {

/// Samples of a transition hint's curve, on each of its two axes.
constexpr int kHintSamplesPerAxis = 8;

/// Stops charged for a layer besides its color stops, for the draws it needs.
constexpr std::uint64_t kLayerStopOverhead = 16;

/// Part of a tile that rounding errors may add to or take from a box measured in tiles.
constexpr double kRelativeSlack = 1e-9;

/// The line that color stops are placed on.
struct GradientLine {
  double length = 0.0;  ///< Length of 100%, in user units.
  double unit = 0.0;    ///< Length of the position 1, in user units. Must be positive.
};

/// A color stop on the gradient line.
struct LineStop {
  double position = 0.0;
  double coverage = 0.0;
  std::optional<double> hint;  ///< Transition hint between the previous stop and this one.
};

bool IsFinite(const Vector2d& vector) {
  return std::isfinite(vector.x) && std::isfinite(vector.y);
}

/// Whether both coordinates of \p point are small enough to draw at.
bool IsDrawable(const Vector2d& point) {
  // INVARIANT: Boxes measured from \p point fit in a float. A renderer may refuse the rest of the
  // frame after a box that does not.
  constexpr double kMaxCoordinate = 1e30;
  return std::abs(point.x) <= kMaxCoordinate && std::abs(point.y) <= kMaxCoordinate;
}

double Coverage(css::RGBA color, MaskMode mode) {
  const double alpha = color.a / 255.0;
  if (mode != MaskMode::Luminance) {
    return alpha;
  }
  const double luminance = 0.2126 * color.r + 0.7152 * color.g + 0.0722 * color.b;
  return std::clamp(luminance / 255.0 * alpha, 0.0, 1.0);
}

/// Position of \p length on \p line.
double LinePosition(const Lengthd& length, const GradientLine& line,
                    const FontMetrics& fontMetrics) {
  // INVARIANT: Positions stay in a range where the difference of any two is finite and exact enough
  // to divide by, or an extreme authored length produces offsets that are not numbers.
  constexpr double kMaxPosition = 1e9;
  const Box2d lineBox = Box2d::FromXYWH(0.0, 0.0, line.length, line.length);
  const double position =
      !length.hasMathExpr() && length.unit == Lengthd::Unit::Percent
          ? length.value / 100.0 * (line.length / line.unit)
          : length.toPixels(lineBox, fontMetrics, Lengthd::Extent::X) / line.unit;
  return std::isfinite(position) ? std::clamp(position, -kMaxPosition, kMaxPosition) : 0.0;
}

/// Raises every position and hint to at least the largest one before it.
void MakePositionsMonotonic(std::vector<LineStop>& stops) {
  double largest = stops.front().position;
  for (std::size_t i = 1; i < stops.size(); ++i) {
    if (stops[i].hint.has_value()) {
      largest = std::max(largest, *stops[i].hint);
      stops[i].hint = largest;
    }
    if (!std::isnan(stops[i].position)) {
      largest = std::max(largest, stops[i].position);
      stops[i].position = largest;
    }
  }
}

/// Spaces each run of stops without a position evenly between its neighbors.
void FillMissingPositions(std::vector<LineStop>& stops) {
  std::size_t previous = 0;
  for (std::size_t i = 1; i < stops.size(); ++i) {
    if (std::isnan(stops[i].position)) {
      continue;
    }
    const double start = stops[previous].position;
    const double step = (stops[i].position - start) / static_cast<double>(i - previous);
    for (std::size_t missing = previous + 1; missing < i; ++missing) {
      stops[missing].position = start + step * static_cast<double>(missing - previous);
    }
    previous = i;
  }
}

/// Appends the stops that approximate the curve of the transition hint of \p to.
void AppendHintSamples(const LineStop& from, const LineStop& to, std::vector<LineStop>& result) {
  const double length = to.position - from.position;
  if (!to.hint.has_value() || !(length > 0.0)) {
    return;
  }
  const double middle = (*to.hint - from.position) / length;
  if (middle <= 0.0) {
    result.push_back({from.position, to.coverage, std::nullopt});
    return;
  }
  if (middle >= 1.0) {
    result.push_back({to.position, from.coverage, std::nullopt});
    return;
  }

  // SPEC: CSS Images 3, section 3.4.2 (Coloring the Gradient Line): the color weight at the
  // fraction P between two stops is P^(log(0.5) / log(H)), where H is the hint's fraction.
  const double exponent = std::log(0.5) / std::log(middle);
  std::array<double, 2 * (kHintSamplesPerAxis - 1)> fractions;
  for (int i = 1; i < kHintSamplesPerAxis; ++i) {
    const double step = static_cast<double>(i) / kHintSamplesPerAxis;
    fractions[static_cast<std::size_t>(2 * i - 2)] = step;
    fractions[static_cast<std::size_t>(2 * i - 1)] = std::pow(step, 1.0 / exponent);
  }
  std::sort(fractions.begin(), fractions.end());
  for (const double fraction : fractions) {
    const double weight = std::pow(fraction, exponent);
    result.push_back({from.position + length * fraction,
                      from.coverage + (to.coverage - from.coverage) * weight, std::nullopt});
  }
}

/// Resolves the positions and coverage of \p stops, with each transition hint replaced by stops.
std::vector<LineStop> ResolveLineStops(std::span<const CssGradientStop> stops,
                                       const GradientLine& line, MaskMode mode,
                                       const FontMetrics& fontMetrics, css::RGBA currentColor) {
  std::vector<LineStop> authored;
  authored.reserve(stops.size());
  for (const CssGradientStop& stop : stops) {
    LineStop& resolved = authored.emplace_back();
    resolved.coverage = Coverage(stop.color.resolve(currentColor, 1.0f), mode);
    resolved.position = stop.position ? LinePosition(*stop.position, line, fontMetrics)
                                      : std::numeric_limits<double>::quiet_NaN();
    if (stop.transitionHint) {
      resolved.hint = LinePosition(*stop.transitionHint, line, fontMetrics);
    }
  }
  if (authored.empty()) {
    return authored;
  }
  if (std::isnan(authored.front().position)) {
    authored.front().position = 0.0;
  }
  if (std::isnan(authored.back().position)) {
    authored.back().position = line.length / line.unit;
  }
  MakePositionsMonotonic(authored);
  FillMissingPositions(authored);

  std::vector<LineStop> result;
  result.reserve(authored.size());
  result.push_back(authored.front());
  for (std::size_t i = 1; i < authored.size(); ++i) {
    AppendHintSamples(authored[i - 1], authored[i], result);
    result.push_back({authored[i].position, authored[i].coverage, std::nullopt});
  }
  return result;
}

/// Average coverage of one repetition of \p stops.
double AverageCoverage(std::span<const LineStop> stops) {
  if (stops.size() < 2) {
    return stops.empty() ? 0.0 : stops.front().coverage;
  }
  // SPEC: CSS Images 3, section 3.3 (Repeating Gradients): when the repetition is too small to
  // draw, the gradient is its average color. Stops at one position count as equally spaced.
  const double length = stops.back().position - stops.front().position;
  const bool spaced = std::isfinite(length) && length > 0.0;
  const double total = spaced ? length : static_cast<double>(stops.size() - 1);
  double sum = 0.0;
  for (std::size_t i = 1; i < stops.size(); ++i) {
    const double weight = spaced ? stops[i].position - stops[i - 1].position : 1.0;
    sum += 0.5 * (stops[i - 1].coverage + stops[i].coverage) * weight;
  }
  return std::clamp(sum / total, 0.0, 1.0);
}

/// The gradient \p gradient, or an undrawable one when the points that define it are out of range.
CssMaskGradient DrawableOrNot(CssMaskGradient gradient, std::initializer_list<Vector2d> points) {
  // INVARIANT: A gradient's points and their squares fit in a float. A renderer otherwise has no
  // paint for the gradient, and draws nothing where it should hide or show something.
  constexpr double kMaxCoordinate = 1e18;
  const bool drawable = std::all_of(points.begin(), points.end(), [](const Vector2d& point) {
    return std::abs(point.x) <= kMaxCoordinate && std::abs(point.y) <= kMaxCoordinate;
  });
  return drawable ? std::move(gradient)
                  : CssMaskGradient{.geometry = CssMaskGradient::Undrawable{}, .stops = {}};
}

CssMaskGradient UniformGradient(double coverage) {
  return CssMaskGradient{.geometry = CssMaskGradient::Uniform{coverage}, .stops = {}};
}

bool HasOneCoverage(std::span<const LineStop> stops) {
  return std::all_of(stops.begin(), stops.end(),
                     [&](const LineStop& stop) { return stop.coverage == stops.front().coverage; });
}

/// Maps \p stops from the line positions [\p first, \p last] to the offsets [0, 1].
std::vector<CssMaskGradient::Stop> ToOffsets(std::span<const LineStop> stops, double first,
                                             double last) {
  std::vector<CssMaskGradient::Stop> result;
  result.reserve(stops.size());
  for (const LineStop& stop : stops) {
    result.push_back(
        {std::clamp((stop.position - first) / (last - first), 0.0, 1.0), stop.coverage});
  }
  return result;
}

/// Device pixels between two isolines of a gradient that are \p distance apart along \p normal.
double DeviceSpacing(const Vector2d& normal, double distance, const Transform2d& tileFromDevice) {
  const Vector2d slope(normal.dot(tileFromDevice.transformVector(Vector2d(1.0, 0.0))),
                       normal.dot(tileFromDevice.transformVector(Vector2d(0.0, 1.0))));
  return distance / slope.length();
}

/// Whether a repetition that is \p distance long along \p normal covers at least one device pixel.
bool IsRepetitionVisible(const Vector2d& normal, double distance,
                         const Transform2d& deviceFromTile) {
  const double determinant = deviceFromTile.determinant();
  if (!std::isfinite(determinant) || determinant == 0.0) {
    return false;
  }
  const double spacing = DeviceSpacing(normal, distance, deviceFromTile.inverse());
  return std::isfinite(spacing) && spacing >= 1.0;
}

/// Device pixels that a user unit along each axis of the tile covers, or 1 for both if
/// \p deviceFromTile shows nothing.
Vector2d DeviceScale(const Transform2d& deviceFromTile) {
  const Vector2d scale(deviceFromTile.transformVector(Vector2d(1.0, 0.0)).length(),
                       deviceFromTile.transformVector(Vector2d(0.0, 1.0)).length());
  return IsFinite(scale) && scale.x > 0.0 && scale.y > 0.0 ? scale : Vector2d(1.0, 1.0);
}

/// Largest distance along each axis from \p point to a point of \p box.
Vector2d FarthestDistance(const Vector2d& point, const Box2d& box) {
  return Vector2d(
      std::max(std::abs(box.topLeft.x - point.x), std::abs(box.bottomRight.x - point.x)),
      std::max(std::abs(box.topLeft.y - point.y), std::abs(box.bottomRight.y - point.y)));
}

/// Largest error of a place in a gradient, in device pixels, that rounding to floats may cause.
constexpr double kMaxGradientError = 0.5;

/// Whether floats are exact enough for details of a gradient at \p farthest, which holds the
/// largest distance along each axis from the origin of its coordinates.
bool IsPlacedInFloat(const Vector2d& farthest, const Vector2d& deviceScale) {
  // INVARIANT: The renderers evaluate gradients with float coordinates. Farther away than this, a
  // mask could show pixels at an edge that it hides, and the edge of its box could move.
  const Vector2d error = farthest * deviceScale * (std::numeric_limits<float>::epsilon() * 0.5);
  return std::max(error.x, error.y) <= kMaxGradientError;
}

/// Whether the repetitions of a gradient can be counted from its first stop, which is \p distance
/// user units away from the origin of the gradient.
bool CanCountRepetitions(double distance, const Vector2d& deviceScale) {
  // INVARIANT: The rounding error of the period grows with every repetition between the first stop
  // and the picture. Up to this distance, it stays below a tenth of a device pixel in a double.
  constexpr double kMaxDeviceDistance = 2e7;
  return std::abs(distance) * std::max(deviceScale.x, deviceScale.y) <= kMaxDeviceDistance;
}

/// Whether floats nearly keep the place, the length and the direction of the gradient line that
/// goes from \p start to \p end.
///
/// @param reach Distance from \p start over which a repeating line is repeated, otherwise 0. The
///   error in the length and the direction grows with it.
bool IsLineKeptInFloat(const Vector2d& start, const Vector2d& end, double reach,
                       const Vector2d& deviceScale) {
  // INVARIANT: tiny-skia shows only the last color for a line that is not longer than this.
  constexpr double kMinLength = 1.0 / (1 << 15);
  constexpr double kMaxRelativeError = 0.01;
  const Vector2d line = end - start;
  const Vector2d farthest(line.x == 0.0 ? 0.0 : std::max(std::abs(start.x), std::abs(end.x)),
                          line.y == 0.0 ? 0.0 : std::max(std::abs(start.y), std::abs(end.y)));
  const double error =
      std::max(farthest.x, farthest.y) * (std::numeric_limits<float>::epsilon() * 0.5);
  const double relativeError = error / line.length();
  return line.length() > kMinLength && relativeError <= kMaxRelativeError &&
         relativeError * reach * std::max(deviceScale.x, deviceScale.y) <= kMaxGradientError &&
         IsPlacedInFloat(farthest, deviceScale);
}

Vector2d LineDirection(const CssLinearGradient& gradient, const Vector2d& tileSize) {
  if (gradient.directionKind == CssLinearGradient::DirectionKind::ToSideOrCorner) {
    // SPEC: CSS Images 3, section 3.1.1: toward a corner, the 50% line passes through the two
    // neighboring corners, so the direction swaps the tile's width and height.
    const Vector2d toCorner(gradient.toX * tileSize.y, gradient.toY * tileSize.x);
    const double length = toCorner.length();
    return std::isfinite(length) && length > 0.0 ? toCorner / length : Vector2d(0.0, 1.0);
  }
  const double radians = gradient.angleDeg * (std::numbers::pi / 180.0);
  return Vector2d(std::sin(radians), -std::cos(radians));
}

/// Moves an end of the line from \p first to \p last outward if two stops share it.
void ExtendSharedEnds(std::span<const LineStop> stops, double& first, double& last) {
  // INVARIANT: No two stops share the offset 0 or 1, or the renderers cannot tell which of the two
  // extends beyond the gradient.
  if (stops[1].position == first) {
    first -= 1.0;
  }
  if (stops[stops.size() - 2].position == last) {
    last += 1.0;
  }
}

CssMaskGradient ResolveLinear(const CssLinearGradient& gradient, MaskMode mode,
                              const Vector2d& tileSize, const Transform2d& deviceFromTile,
                              const FontMetrics& fontMetrics, css::RGBA currentColor) {
  const Vector2d direction = LineDirection(gradient, tileSize);
  const double lineLength = std::abs(tileSize.x * direction.x) + std::abs(tileSize.y * direction.y);
  if (!std::isfinite(lineLength) || !(lineLength > 0.0)) {
    return UniformGradient(0.0);
  }
  const std::vector<LineStop> stops = ResolveLineStops(
      gradient.stops, GradientLine{lineLength, lineLength}, mode, fontMetrics, currentColor);
  if (stops.empty()) {
    return UniformGradient(0.0);
  }
  if (HasOneCoverage(stops)) {
    return UniformGradient(stops.front().coverage);
  }

  double first = stops.front().position;
  double last = stops.back().position;
  if (gradient.repeating) {
    if (!CanCountRepetitions(first * lineLength, DeviceScale(deviceFromTile))) {
      return CssMaskGradient{.geometry = CssMaskGradient::Undrawable{}, .stops = {}};
    }
    if (!IsRepetitionVisible(direction, (last - first) * lineLength, deviceFromTile)) {
      return UniformGradient(AverageCoverage(stops));
    }
  } else {
    ExtendSharedEnds(stops, first, last);
  }

  const Vector2d lineStart = tileSize * 0.5 - direction * (lineLength * 0.5);
  Vector2d start = lineStart + direction * (first * lineLength);
  Vector2d end = lineStart + direction * (last * lineLength);
  double reach = 0.0;
  if (gradient.repeating) {
    // INVARIANT: The line of a repeating gradient starts within one period of the origin, because
    // the error of floats there grows with every repetition. Whole periods and shifts to the side
    // do not change the picture.
    const double period = (last - first) * lineLength;
    const double phase = std::fmod(start.dot(direction), period);
    start = direction * phase;
    end = direction * (phase + period);
    reach = tileSize.length();
  }
  if (!IsLineKeptInFloat(start, end, reach, DeviceScale(deviceFromTile))) {
    return CssMaskGradient{.geometry = CssMaskGradient::Undrawable{}, .stops = {}};
  }
  return DrawableOrNot(
      CssMaskGradient{
          .geometry = CssMaskGradient::Linear{.start = start, .end = end},
          .stops = ToOffsets(stops, first, last),
          .spreadMethod =
              gradient.repeating ? GradientSpreadMethod::Repeat : GradientSpreadMethod::Pad,
      },
      {start, end});
}

/// Offset of \p position from the near edge of a tile of \p size.
double CenterCoordinate(const RadialClipPath::Position& position, double size, const Box2d& tileBox,
                        const FontMetrics& fontMetrics, Lengthd::Extent extent) {
  const double offset = position.offset.toPixels(tileBox, fontMetrics, extent);
  return position.fromFarEdge ? size - offset : offset;
}

Vector2d EndingShapeRadii(const CssRadialGradient& gradient, const Vector2d& center,
                          const Vector2d& tileSize, const FontMetrics& fontMetrics) {
  using Extent = CssRadialGradient::Extent;
  if (gradient.extent == Extent::Explicit) {
    const Box2d tileBox = Box2d::WithSize(tileSize);
    const double radiusX =
        gradient.radiusX ? gradient.radiusX->toPixels(tileBox, fontMetrics, Lengthd::Extent::X)
                         : 0.0;
    const double radiusY =
        gradient.radiusY ? gradient.radiusY->toPixels(tileBox, fontMetrics, Lengthd::Extent::Y)
                         : radiusX;
    // SPEC: CSS Images 3, section 3.2.1, and CSS Values 4, section 10.12: a negative radius is
    // invalid when it is written directly, so the parser rejects it. The result of a math function
    // is clamped to the range of the radius, which starts at 0.
    return Vector2d(std::max(radiusX, 0.0), std::max(radiusY, 0.0));
  }

  const bool farthest =
      gradient.extent == Extent::FarthestSide || gradient.extent == Extent::FarthestCorner;
  const bool corner =
      gradient.extent == Extent::ClosestCorner || gradient.extent == Extent::FarthestCorner;
  const auto sideDistance = [farthest](double position, double size) {
    const double near = std::abs(position);
    const double far = std::abs(size - position);
    return farthest ? std::max(near, far) : std::min(near, far);
  };
  const Vector2d sides(sideDistance(center.x, tileSize.x), sideDistance(center.y, tileSize.y));
  if (gradient.shape == CssRadialGradient::Shape::Circle) {
    const double side = farthest ? std::max(sides.x, sides.y) : std::min(sides.x, sides.y);
    const double radius = corner ? sides.length() : side;
    return Vector2d(radius, radius);
  }
  // SPEC: CSS Images 3, section 3.2.1: an ellipse sized to a corner keeps the aspect ratio of the
  // ellipse sized to the matching side, which makes it larger by the square root of two.
  return corner ? sides * std::numbers::sqrt2 : sides;
}

/// Removes the stops at and before the center of a radial gradient, so that the first is at 0.
void StartAtCenter(std::vector<LineStop>& stops) {
  const auto visible = std::find_if(stops.begin(), stops.end(),
                                    [](const LineStop& stop) { return stop.position > 0.0; });
  if (visible == stops.begin()) {
    stops.insert(stops.begin(), LineStop{0.0, stops.front().coverage, std::nullopt});
    return;
  }
  const LineStop before = *(visible - 1);
  double coverage = before.coverage;
  if (visible != stops.end()) {
    coverage += (visible->coverage - before.coverage) * -before.position /
                (visible->position - before.position);
  }
  stops.erase(stops.begin(), visible - 1);
  stops.front() = LineStop{0.0, coverage, std::nullopt};
}

/// How the ending shape of a radial gradient is drawn.
struct RadialGeometry {
  /// Half the width and height of the ellipse at the stop position 1, in user units.
  Vector2d unitRadii;
  /// Device pixels that a user unit along each axis of the tile covers.
  Vector2d deviceScale;

  /// Device pixels that \ref unitRadii covers along each axis of the tile.
  Vector2d deviceRadii() const { return unitRadii * deviceScale; }
  /// Radius of the circle that is drawn for the ellipse of \ref unitRadii.
  double circleRadius() const {
    // INVARIANT: However long the ellipse is, the transforms from the circle to the tile and to the
    // device have a determinant of at least 1e-10, unless the tile itself is skewed almost flat.
    // The renderers refuse a gradient whose determinant is near zero, which counts as a loss. A
    // unit of the circle is about a device pixel, unless a user unit covers very many of them.
    constexpr double kMaxDeviceScale = 1e5;
    const Vector2d radii = deviceRadii();
    return std::sqrt(radii.x * radii.y) *
           std::min(1.0, kMaxDeviceScale / std::sqrt(deviceScale.x * deviceScale.y));
  }
  /// Maps that circle around the origin to the ellipse around \p center.
  Transform2d tileFromCircle(const Vector2d& center) const {
    return Transform2d::Scale(unitRadii / circleRadius()) * Transform2d::Translate(center);
  }
};

CssMaskGradient ResolveRadialPad(std::vector<LineStop> stops, const RadialGeometry& shape,
                                 const Vector2d& center) {
  // SPEC: CSS Images 3, section 3.2.3 (Degenerate Radial Gradients): an ending shape with a width
  // but no height shows the last color. So does one whose stops are all closer to its center line
  // than any raster can show, which would give the renderers a radius near zero.
  constexpr double kMinVisibleDistance = 1e-3;
  const Vector2d deviceRadii = shape.deviceRadii();
  StartAtCenter(stops);
  double last = stops.back().position;
  if (last * std::min(deviceRadii.x, deviceRadii.y) < kMinVisibleDistance) {
    return UniformGradient(stops.back().coverage);
  }
  if (HasOneCoverage(stops)) {
    return UniformGradient(stops.front().coverage);
  }
  if (stops[stops.size() - 2].position == last) {
    last += 1.0;
  }
  const double outerRadius = last * shape.circleRadius();
  return DrawableOrNot(
      CssMaskGradient{
          .geometry = CssMaskGradient::Radial{.innerRadius = 0.0,
                                              .outerRadius = outerRadius,
                                              .tileFromCircle = shape.tileFromCircle(center)},
          .stops = ToOffsets(stops, 0.0, last),
          .spreadMethod = GradientSpreadMethod::Pad,
      },
      {Vector2d(outerRadius, 0.0), center});
}

CssMaskGradient ResolveRadialRepeat(const std::vector<LineStop>& stops, const RadialGeometry& shape,
                                    const Vector2d& center, const Transform2d& deviceFromTile) {
  const double first = stops.front().position;
  const double length = stops.back().position - first;
  if (!CanCountRepetitions(first * std::max(shape.unitRadii.x, shape.unitRadii.y),
                           shape.deviceScale)) {
    return CssMaskGradient{.geometry = CssMaskGradient::Undrawable{}, .stops = {}};
  }
  if (!IsRepetitionVisible(Vector2d(1.0, 0.0), length * shape.unitRadii.x, deviceFromTile) ||
      !IsRepetitionVisible(Vector2d(0.0, 1.0), length * shape.unitRadii.y, deviceFromTile)) {
    return UniformGradient(AverageCoverage(stops));
  }
  const double inner = std::fmod(std::fmod(first, length) + length, length);
  const double outerRadius = (inner + length) * shape.circleRadius();
  return DrawableOrNot(
      CssMaskGradient{
          .geometry = CssMaskGradient::Radial{.innerRadius = inner * shape.circleRadius(),
                                              .outerRadius = outerRadius,
                                              .tileFromCircle = shape.tileFromCircle(center)},
          .stops = ToOffsets(stops, first, first + length),
          .spreadMethod = GradientSpreadMethod::Repeat,
      },
      {Vector2d(outerRadius, 0.0), center});
}

/// The length of the stop position 1, in user units, for an ending shape that is \p radiusX wide.
double RadialStopUnit(double radiusX, const Vector2d& deviceScale) {
  // INVARIANT: A shape that is too narrow to see still has stops at absolute positions, so their
  // positions are then measured in device pixels and not in radii.
  constexpr double kMinDeviceRadius = 1e-3;
  return radiusX * deviceScale.x >= kMinDeviceRadius ? radiusX : 1.0 / deviceScale.x;
}

/// How many times as long as its other radius the radius of an ellipse is drawn at most, if it is
/// seen up to \p farthest device pixels away from its center along that radius.
double MaxDeviceRatio(double farthest) {
  // INVARIANT: A radius is only shortened if that moves no edge in the picture by more than
  // kMaxShift device pixels. At the distance d along a radius r, an edge moves by at most d / r
  // times the other radius. A shorter one could otherwise show what the gradient hides.
  constexpr double kMaxShift = 1e-3;
  constexpr double kAlwaysExact = 1e6;
  return std::max(kAlwaysExact, farthest / kMaxShift);
}

/// The geometry to draw for an ending shape of \p radii, whose stops are measured in \p unit.
/// \p farthest is the largest distance along each axis from its center to a drawn point.
RadialGeometry ResolveRadialGeometry(const Vector2d& radii, CssRadialGradient::Shape shape,
                                     double unit, const Vector2d& farthest,
                                     const Vector2d& deviceScale) {
  // SPEC: CSS Images 3, section 3.2.3: a circle without a radius is drawn as a very small circle,
  // and an ellipse without a width as a very narrow and very tall one. Percentages are then at the
  // center, but stops at absolute positions stay visible.
  Vector2d unitRadii = radii;
  if (shape == CssRadialGradient::Shape::Circle) {
    unitRadii = Vector2d(unit, unit);
  } else if (unit != radii.x) {
    unitRadii = Vector2d(
        unit, radii.x > 0.0 ? unit * (radii.y / radii.x) : std::numeric_limits<double>::infinity());
  }
  const double heightToWidth = deviceScale.x / deviceScale.y;
  unitRadii.y = std::min(unitRadii.y,
                         unitRadii.x * heightToWidth * MaxDeviceRatio(farthest.y * deviceScale.y));
  unitRadii.x = std::min(unitRadii.x,
                         unitRadii.y / heightToWidth * MaxDeviceRatio(farthest.x * deviceScale.x));
  return RadialGeometry{.unitRadii = unitRadii, .deviceScale = deviceScale};
}

CssMaskGradient ResolveRadial(const CssRadialGradient& gradient, MaskMode mode,
                              const Vector2d& tileSize, const Box2d& drawnBox,
                              const Transform2d& deviceFromTile, const FontMetrics& fontMetrics,
                              css::RGBA currentColor) {
  const Box2d tileBox = Box2d::WithSize(tileSize);
  const Vector2d center(
      CenterCoordinate(gradient.center.x, tileSize.x, tileBox, fontMetrics, Lengthd::Extent::X),
      CenterCoordinate(gradient.center.y, tileSize.y, tileBox, fontMetrics, Lengthd::Extent::Y));
  const Vector2d radii = EndingShapeRadii(gradient, center, tileSize, fontMetrics);
  if (!IsFinite(center) || !IsFinite(radii)) {
    return CssMaskGradient{.geometry = CssMaskGradient::Undrawable{}, .stops = {}};
  }
  const Vector2d deviceScale = DeviceScale(deviceFromTile);
  const double unit = RadialStopUnit(radii.x, deviceScale);
  std::vector<LineStop> stops =
      ResolveLineStops(gradient.stops, GradientLine{.length = radii.x, .unit = unit}, mode,
                       fontMetrics, currentColor);
  if (stops.empty()) {
    return UniformGradient(0.0);
  }
  if (HasOneCoverage(stops)) {
    return UniformGradient(stops.front().coverage);
  }
  const RadialGeometry shape = ResolveRadialGeometry(
      radii, gradient.shape, unit, FarthestDistance(center, drawnBox), deviceScale);
  return gradient.repeating ? ResolveRadialRepeat(stops, shape, center, deviceFromTile)
                            : ResolveRadialPad(std::move(stops), shape, center);
}

struct TileAxis {
  double start = 0.0;
  double period = 0.0;
  bool repeats = false;
};

/// Places tiles of \p tileSize along one axis of the positioning area.
TileAxis ResolveTileAxis(double areaStart, double areaSize, double tileSize,
                         const RadialClipPath::Position& position, MaskRepeatKeyword repeat,
                         const FontMetrics& fontMetrics, Lengthd::Extent extent) {
  // SPEC: CSS Backgrounds 3, section 2.4: `space` fits whole tiles, ignores the position and puts
  // the first and last tile at the edges, unless fewer than two tiles fit; then one is placed.
  if (repeat == MaskRepeatKeyword::Space) {
    const double count = std::floor(areaSize / tileSize + kRelativeSlack);
    if (count >= 2.0) {
      return TileAxis{areaStart, (areaSize - tileSize) / (count - 1.0), true};
    }
    repeat = MaskRepeatKeyword::NoRepeat;
  }

  const double available = areaSize - tileSize;
  const Box2d availableBox = Box2d::FromXYWH(0.0, 0.0, available, available);
  const double offset = position.offset.toPixels(availableBox, fontMetrics, extent);
  return TileAxis{areaStart + (position.fromFarEdge ? available - offset : offset), tileSize,
                  repeat != MaskRepeatKeyword::NoRepeat};
}

/// The size of a tile after `round` changed it to fit \p areaSize a whole number of times.
double RoundTileAxis(double areaSize, double tileSize) {
  return areaSize / std::max(1.0, std::round(areaSize / tileSize));
}

/// Applies `round` to \p size.
Vector2d RoundTileSize(const MaskRepeat& repeat, const Vector2d& areaSize, const Vector2d& size,
                       bool autoWidth, bool autoHeight) {
  const bool roundX = repeat.x == MaskRepeatKeyword::Round;
  const bool roundY = repeat.y == MaskRepeatKeyword::Round;
  Vector2d rounded(roundX ? RoundTileAxis(areaSize.x, size.x) : size.x,
                   roundY ? RoundTileAxis(areaSize.y, size.y) : size.y);
  // SPEC: CSS Backgrounds 3, section 2.9: when only one axis is `round` and the size of the other
  // one is `auto`, the other axis is scaled to keep the aspect ratio.
  if (roundX && !roundY && autoHeight) {
    rounded.y = size.y * rounded.x / size.x;
  } else if (roundY && !roundX && autoWidth) {
    rounded.x = size.x * rounded.y / size.y;
  }
  return rounded;
}

bool IsPositiveSize(const Vector2d& size) {
  return size.x > 0.0 && size.y > 0.0;
}

/// Whether tiles of \p size can be counted and placed.
bool IsUsableTileSize(const Vector2d& size) {
  // INVARIANT: The number of tiles across an area, and the scale from a tile to its raster, are
  // finite. A smaller tile would be drawn at positions that are not numbers.
  constexpr double kMinTileSize = 1e-30;
  return IsFinite(size) && std::min(size.x, size.y) >= kMinTileSize;
}

/// Resolves the tile size of \p layer, which is not positive when the layer paints nothing.
Vector2d ResolveTileSize(const components::ResolvedMaskLayer& layer, const Box2d& originBox,
                         const FontMetrics& fontMetrics) {
  // SPEC: CSS Backgrounds 3, section 2.9: an image without a natural size or ratio, such as a
  // gradient, takes the size of the positioning area for `auto`, `cover` and `contain`.
  const bool lengths = layer.size.mode == MaskSize::Mode::Lengths;
  const std::optional<Lengthd> width = lengths ? layer.size.width : std::nullopt;
  const std::optional<Lengthd> height = lengths ? layer.size.height : std::nullopt;
  const Vector2d size(
      width ? width->toPixels(originBox, fontMetrics, Lengthd::Extent::X) : originBox.width(),
      height ? height->toPixels(originBox, fontMetrics, Lengthd::Extent::Y) : originBox.height());
  return IsPositiveSize(size) ? RoundTileSize(layer.repeat, originBox.size(), size,
                                              /*autoWidth=*/!width, /*autoHeight=*/!height)
                              : Vector2d();
}

PaintParams WhitePaint(double coverage) {
  const double alpha = std::round(std::clamp(coverage, 0.0, 1.0) * 255.0);
  PaintParams paint;
  paint.fill =
      PaintServer::Solid(css::Color(css::RGBA(255, 255, 255, static_cast<std::uint8_t>(alpha))));
  return paint;
}

/// Creates a gradient paint server for \p gradient, which must not be uniform. The coordinates of
/// the paint start at the point \p origin of the tile.
PaintParams GradientPaint(Registry& registry, const CssMaskGradient& gradient,
                          const Vector2d& origin) {
  const EntityHandle server(registry, registry.create());
  auto& computed = server.emplace<components::ComputedGradientComponent>();
  computed.initialized = true;
  computed.gradientUnits = GradientUnits::UserSpaceOnUse;
  computed.spreadMethod = gradient.spreadMethod;
  computed.stops.reserve(gradient.stops.size());
  for (const CssMaskGradient::Stop& stop : gradient.stops) {
    const double alpha = std::round(stop.coverage * 255.0);
    computed.stops.push_back(GradientStop{
        .offset = static_cast<float>(stop.offset),
        .color = css::Color(css::RGBA(255, 255, 255, static_cast<std::uint8_t>(alpha)))});
  }

  const auto pixels = [](double value) { return Lengthd(value, Lengthd::Unit::Px); };
  if (const auto* linear = std::get_if<CssMaskGradient::Linear>(&gradient.geometry)) {
    auto& component = server.emplace<components::ComputedLinearGradientComponent>();
    component.x1 = pixels(linear->start.x - origin.x);
    component.y1 = pixels(linear->start.y - origin.y);
    component.x2 = pixels(linear->end.x - origin.x);
    component.y2 = pixels(linear->end.y - origin.y);
  } else if (const auto* radial = std::get_if<CssMaskGradient::Radial>(&gradient.geometry)) {
    auto& component = server.emplace<components::ComputedRadialGradientComponent>();
    component.cx = pixels(0.0);
    component.cy = pixels(0.0);
    component.r = pixels(radial->outerRadius);
    component.fr = pixels(radial->innerRadius);
    auto& transform = server.emplace<components::ComputedLocalTransformComponent>();
    transform.parentFromEntity = radial->tileFromCircle * Transform2d::Translate(-origin);
    transform.rawCssTransform = CssTransform(transform.parentFromEntity);
  }

  PaintParams paint;
  paint.fill = components::PaintResolvedReference{.reference = ResolvedReference{server},
                                                  .fallback = std::nullopt,
                                                  .subtreeInfo = std::nullopt,
                                                  .contextRemap = std::nullopt};
  return paint;
}

/// Whether the extent from \p start to \p end is about as long between the nearest floats. A unit
/// covers \p deviceScale device pixels.
bool KeepsSizeInFloat(double start, double end, double deviceScale) {
  // INVARIANT: Renderers draw boxes and evaluate gradients with float coordinates. Far from the
  // origin, both edges of a box round to one coordinate, and the box draws nothing. A smaller error
  // only moves an edge.
  constexpr double kMaxRelativeError = 0.01;
  constexpr double kMaxDeviceError = 0.01;
  constexpr double kMaxFloat = std::numeric_limits<float>::max();
  if (!(std::max(std::abs(start), std::abs(end)) <= kMaxFloat)) {
    return false;
  }
  const double floatSize = static_cast<double>(static_cast<float>(end)) - static_cast<float>(start);
  const double size = end - start;
  return std::abs(floatSize - size) <=
         std::max(size * kMaxRelativeError, kMaxDeviceError / deviceScale);
}

/// \ref KeepsSizeInFloat for both axes of \p box.
bool KeepsSizeInFloat(const Box2d& box, const Transform2d& deviceFromBox) {
  const Vector2d deviceScale = DeviceScale(deviceFromBox);
  return KeepsSizeInFloat(box.topLeft.x, box.bottomRight.x, deviceScale.x) &&
         KeepsSizeInFloat(box.topLeft.y, box.bottomRight.y, deviceScale.y);
}

/// The point of \p box that is nearest to \p point.
Vector2d NearestPoint(const Box2d& box, const Vector2d& point) {
  return Vector2d(std::clamp(point.x, box.topLeft.x, box.bottomRight.x),
                  std::clamp(point.y, box.topLeft.y, box.bottomRight.y));
}

/// Draws one gradient over a box of tile space.
class GradientPainter {
public:
  GradientPainter(RendererInterface& renderer, Registry& registry, const CssMaskGradient& gradient,
                  const Box2d& tileSpaceBox, const Transform2d& deviceFromTile)
      : renderer_(renderer), tileSpaceBox_(tileSpaceBox) {
    // INVARIANT: The box of a uniform or radial gradient is drawn from an origin near its details,
    // which a transform in doubles places. Renderers use floats, and a detail far from the origin
    // would move at a high zoom. A linear gradient keeps the origin of the tile, where
    // IsLineKeptInFloat() has checked it.
    Transform2d tileFromGradient;
    if (const auto* uniform = std::get_if<CssMaskGradient::Uniform>(&gradient.geometry)) {
      origin_ = NearestPoint(tileSpaceBox, Vector2d());
      tileFromGradient = Transform2d::Translate(origin_);
      paint_ = WhitePaint(uniform->coverage);
    } else {
      if (const auto* radial = std::get_if<CssMaskGradient::Radial>(&gradient.geometry)) {
        tileFromGradient = radial->tileFromCircle;
        origin_ = NearestPoint(tileSpaceBox, tileFromGradient.transformPosition(Vector2d()));
        drawable_ = IsPlacedInFloat(
            FarthestDistance(tileFromGradient.transformPosition(Vector2d()), tileSpaceBox),
            DeviceScale(deviceFromTile));
      }
      paint_ = GradientPaint(registry, gradient, origin_);
    }
    drawable_ = drawable_ && KeepsSizeInFloat(tileFromGradient.inverse().transformBox(tileSpaceBox),
                                              tileFromGradient * deviceFromTile);
  }

  /// Draws the gradient of the tile that \p targetFromTile places. Returns false when the box is
  /// too far from the origin of the gradient to draw.
  [[nodiscard]] bool draw(const Transform2d& targetFromTile) {
    if (!drawable_) {
      return false;
    }
    renderer_.setTransform(Transform2d::Translate(origin_) * targetFromTile);
    renderer_.setPaint(paint_);
    renderer_.drawRect(tileSpaceBox_ + -origin_, StrokeParams{});
    return true;
  }

private:
  RendererInterface& renderer_;
  PaintParams paint_;
  Box2d tileSpaceBox_;
  Vector2d origin_;       ///< Point of the tile where the coordinates of the paint start.
  bool drawable_ = true;  ///< Whether floats are exact enough for the box and the gradient.
};

Box2d Intersection(const Box2d& a, const Box2d& b) {
  const Vector2d topLeft(std::max(a.topLeft.x, b.topLeft.x), std::max(a.topLeft.y, b.topLeft.y));
  return Box2d(topLeft, Vector2d(std::max(topLeft.x, std::min(a.bottomRight.x, b.bottomRight.x)),
                                 std::max(topLeft.y, std::min(a.bottomRight.y, b.bottomRight.y))));
}

/// The part of \p paintBox that the tiles of \p tiling can cover.
Box2d TiledBox(const CssMaskTiling& tiling, const Box2d& paintBox) {
  Box2d reach = paintBox;
  if (!tiling.repeatX) {
    reach.topLeft.x = tiling.tile.topLeft.x;
    reach.bottomRight.x = tiling.tile.bottomRight.x;
  }
  if (!tiling.repeatY) {
    reach.topLeft.y = tiling.tile.topLeft.y;
    reach.bottomRight.y = tiling.tile.bottomRight.y;
  }
  return Intersection(paintBox, reach);
}

/// Whether the tiles leave no gaps between them on an axis where they repeat.
bool HasNoGaps(const CssMaskTiling& tiling) {
  return (!tiling.repeatX || tiling.period.x <= tiling.tile.width()) &&
         (!tiling.repeatY || tiling.period.y <= tiling.tile.height());
}

/// The box to draw for the tile at the origin of a pattern cell. On an axis without gaps it reaches
/// into the neighboring cells, so that the edge of the cell gets no soft edge.
Box2d CellTileBox(const CssMaskTiling& tiling) {
  const Vector2d size = tiling.tile.size();
  const Vector2d reach(tiling.period.x > size.x ? 0.0 : size.x,
                       tiling.period.y > size.y ? 0.0 : size.y);
  return Box2d(-reach, size + reach);
}

/// Starts the pattern for \p cell, with a window when one cell is too large to rasterize.
///
/// @param renderer Renderer that records the pattern.
/// @param cell One repetition of the pattern, at the origin.
/// @param entityFromCell Placement of the cell.
/// @param placement Where the layer is painted.
/// @param visibleBox The painted part of the surface.
/// @return The origins of the cells to draw, empty when the renderer refused the pattern.
std::vector<Vector2d> BeginCells(RendererInterface& renderer, const Box2d& cell,
                                 const Transform2d& entityFromCell,
                                 const CssMaskLayerPlacement& placement, const Box2d& visibleBox) {
  const Transform2d deviceFromSurface = Transform2d::Scale(placement.rasterFromSurfaceScale);
  const Transform2d deviceFromCell =
      entityFromCell * placement.surfaceFromEntity * deviceFromSurface;
  if (!PatternTileNeedsWindow(cell, deviceFromCell)) {
    return renderer.beginPatternTile(cell, entityFromCell) ? std::vector<Vector2d>{Vector2d()}
                                                           : std::vector<Vector2d>{};
  }
  std::optional<PatternTileWindow> window = ComputePatternTileWindow(
      PatternTileWindowParams{.tileRect = cell,
                              .deviceFromPattern = deviceFromCell,
                              .paintedBounds = deviceFromSurface.transformBox(visibleBox),
                              .maxRasterSize = placement.maxWindowRasterSize});
  if (!window ||
      !renderer.beginPatternWindow(window->rect.toOrigin(),
                                   Transform2d::Translate(window->rect.topLeft) * entityFromCell,
                                   window->rasterSize)) {
    return {};
  }
  for (Vector2d& origin : window->tileOrigins) {
    origin -= window->rect.topLeft;
  }
  return std::move(window->tileOrigins);
}

/// Fills \p paintBox with the repeated tile. Returns false when a part of it is lost.
bool DrawRepeated(RendererInterface& renderer, GradientPainter& painter,
                  const CssMaskTiling& tiling, const Box2d& paintBox,
                  const CssMaskLayerPlacement& placement) {
  const Box2d cell = Box2d::WithSize(tiling.period);
  Box2d visibleBox = placement.surfaceFromEntity.transformBox(paintBox);
  if (!HasKnownPlace(visibleBox)) {
    return false;
  }
  if (placement.visibleSurfaceBounds) {
    visibleBox = Intersection(visibleBox, *placement.visibleSurfaceBounds);
    if (visibleBox.isEmpty()) {
      return true;
    }
  }
  renderer.setTransform(placement.surfaceFromEntity);
  const std::vector<Vector2d> origins = BeginCells(
      renderer, cell, Transform2d::Translate(tiling.tile.topLeft), placement, visibleBox);
  if (origins.empty()) {
    return false;
  }
  bool drawn = true;
  for (const Vector2d& origin : origins) {
    if (origins.size() > 1) {
      ResolvedClip clip;
      clip.clipRect = cell + origin;
      renderer.setTransform(Transform2d());
      renderer.pushClip(clip);
    }
    drawn = painter.draw(Transform2d::Translate(origin)) && drawn;
    if (origins.size() > 1) {
      renderer.popClip();
    }
  }
  renderer.endPatternTile(/*forStroke=*/false, std::nullopt);

  renderer.setTransform(placement.surfaceFromEntity);
  renderer.setPaint(WhitePaint(1.0));
  renderer.drawRect(paintBox, StrokeParams{});
  return drawn;
}

/// The tile that covers all of \p box, or nullopt when \p box needs several tiles or has gaps.
std::optional<Vector2d> SingleTileOrigin(const CssMaskTiling& tiling, const Box2d& box) {
  const auto origin = [](double tileStart, double tileSize, double period, bool repeats,
                         double start, double end) -> std::optional<double> {
    if (!repeats) {
      return tileStart;
    }
    const double slack = tileSize * kRelativeSlack;
    const double candidate = tileStart + std::floor((start + slack - tileStart) / period) * period;
    return end <= candidate + tileSize + slack ? std::optional(candidate) : std::nullopt;
  };
  const std::optional<double> x =
      origin(tiling.tile.topLeft.x, tiling.tile.width(), tiling.period.x, tiling.repeatX,
             box.topLeft.x, box.bottomRight.x);
  const std::optional<double> y =
      origin(tiling.tile.topLeft.y, tiling.tile.height(), tiling.period.y, tiling.repeatY,
             box.topLeft.y, box.bottomRight.y);
  return x && y ? std::optional(Vector2d(*x, *y)) : std::nullopt;
}

std::span<const CssGradientStop> LayerStops(const components::ResolvedMaskLayer& layer) {
  if (const auto* linear = std::get_if<const CssLinearGradient*>(&layer.cssImage)) {
    return (*linear)->stops;
  }
  if (const auto* radial = std::get_if<const CssRadialGradient*>(&layer.cssImage)) {
    return (*radial)->stops;
  }
  return {};
}

}  // namespace

std::optional<CssMaskTiling> ResolveCssMaskTiling(const components::ResolvedMaskLayer& layer,
                                                  const Box2d& originBox,
                                                  const FontMetrics& fontMetrics) {
  const Vector2d size = ResolveTileSize(layer, originBox, fontMetrics);
  if (!IsUsableTileSize(size)) {
    return std::nullopt;
  }
  const TileAxis x =
      ResolveTileAxis(originBox.topLeft.x, originBox.width(), size.x, layer.position.x,
                      layer.repeat.x, fontMetrics, Lengthd::Extent::X);
  const TileAxis y =
      ResolveTileAxis(originBox.topLeft.y, originBox.height(), size.y, layer.position.y,
                      layer.repeat.y, fontMetrics, Lengthd::Extent::Y);
  const Vector2d topLeft(x.start, y.start);
  if (!IsDrawable(topLeft) || !IsDrawable(topLeft + size)) {
    return std::nullopt;
  }
  return CssMaskTiling{.tile = Box2d(topLeft, topLeft + size),
                       .period = Vector2d(x.period, y.period),
                       .repeatX = x.repeats,
                       .repeatY = y.repeats};
}

CssMaskGradient ResolveCssMaskGradient(const components::ResolvedMaskLayer& layer,
                                       const Vector2d& tileSize, const Box2d& drawnBox,
                                       const Transform2d& deviceFromTile,
                                       const FontMetrics& fontMetrics, css::RGBA currentColor) {
  if (const auto* linear = std::get_if<const CssLinearGradient*>(&layer.cssImage)) {
    return ResolveLinear(**linear, layer.mode, tileSize, deviceFromTile, fontMetrics, currentColor);
  }
  if (const auto* radial = std::get_if<const CssRadialGradient*>(&layer.cssImage)) {
    return ResolveRadial(**radial, layer.mode, tileSize, drawnBox, deviceFromTile, fontMetrics,
                         currentColor);
  }
  return UniformGradient(0.0);
}

std::uint64_t CssMaskLayerStopCost(const components::ResolvedMaskLayer& layer) {
  const std::span<const CssGradientStop> stops = LayerStops(layer);
  const auto hints = std::count_if(stops.begin(), stops.end(), [](const CssGradientStop& stop) {
    return stop.transitionHint.has_value();
  });
  return stops.size() + static_cast<std::uint64_t>(hints) * 2 * (kHintSamplesPerAxis - 1) +
         kLayerStopOverhead;
}

bool DrawCssMaskLayer(RendererInterface& renderer, Registry& gradientRegistry,
                      const components::ResolvedMaskLayer& layer,
                      const CssMaskLayerPlacement& placement) {
  const std::span<const CssGradientStop> stops = LayerStops(layer);
  if (std::none_of(stops.begin(), stops.end(), [&](const CssGradientStop& stop) {
        return stop.color.resolve(placement.currentColor, 1.0f).a > 0;
      })) {
    return true;
  }
  const std::optional<CssMaskTiling> tiling =
      ResolveCssMaskTiling(layer, placement.originBox, placement.fontMetrics);
  if (!tiling) {
    // INVARIANT: Only a tile without a size covers nothing. Any other tile is out of range.
    return !IsPositiveSize(ResolveTileSize(layer, placement.originBox, placement.fontMetrics));
  }
  const Box2d paintBox = TiledBox(*tiling, placement.paintBox);
  if (paintBox.isEmpty()) {
    return true;
  }

  const Transform2d deviceFromTile = Transform2d::Translate(tiling->tile.topLeft) *
                                     placement.surfaceFromEntity *
                                     Transform2d::Scale(placement.rasterFromSurfaceScale);
  const std::optional<Vector2d> tileOrigin = SingleTileOrigin(*tiling, paintBox);
  const Box2d drawnBox = tileOrigin ? paintBox + -*tileOrigin : CellTileBox(*tiling);
  const CssMaskGradient gradient =
      ResolveCssMaskGradient(layer, tiling->tile.size(), drawnBox, deviceFromTile,
                             placement.fontMetrics, placement.currentColor);
  if (std::holds_alternative<CssMaskGradient::Undrawable>(gradient.geometry)) {
    return false;
  }
  if (std::holds_alternative<CssMaskGradient::Uniform>(gradient.geometry) &&
      (tileOrigin || HasNoGaps(*tiling))) {
    return GradientPainter(renderer, gradientRegistry, gradient, paintBox, deviceFromTile)
        .draw(placement.surfaceFromEntity);
  }
  GradientPainter painter(renderer, gradientRegistry, gradient, drawnBox, deviceFromTile);
  if (tileOrigin) {
    return painter.draw(Transform2d::Translate(*tileOrigin) * placement.surfaceFromEntity);
  }
  return DrawRepeated(renderer, painter, *tiling, paintBox, placement);
}

}  // namespace donner::svg
