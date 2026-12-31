#include "donner/lottie/LottiePlayer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/css/Color.h"
#include "donner/lottie/LottieEvaluator.h"
#include "donner/lottie/LottiePathOps.h"
#include "donner/lottie/LottieTypes.h"
#include "donner/svg/core/Gradient.h"
#include "donner/svg/core/MaskType.h"
#include "donner/svg/core/MixBlendMode.h"
#include "donner/svg/core/PreserveAspectRatio.h"
#include "donner/svg/core/Stroke.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/resources/ImageResource.h"

namespace donner::lottie {
namespace {

constexpr double kPi = 3.14159265358979323846;

double DegreesToRadians(double degrees) {
  return degrees * (kPi / 180.0);
}

bool IsFinitePoint(const Vector2d& pt) {
  return std::isfinite(pt.x) && std::isfinite(pt.y);
}

bool IsFiniteTransform(const Transform2d& destFromSource) {
  for (double entry : destFromSource.data) {
    if (!std::isfinite(entry)) {
      return false;
    }
  }
  return true;
}

css::RGBA ToRgba(const Color4d& color, double opacityMultiplier) {
  const double clampedOpacity =
      std::isfinite(opacityMultiplier) ? std::clamp(opacityMultiplier, 0.0, 1.0) : 0.0;
  const auto channel = [](double v) {
    const double safe = std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0;
    return static_cast<std::uint8_t>(std::lround(safe * 255.0));
  };
  return css::RGBA(channel(color.r), channel(color.g), channel(color.b),
                   channel(color.a * clampedOpacity));
}

svg::MixBlendMode ConvertBlendMode(int bm) {
  static constexpr std::array<svg::MixBlendMode, 17> kBlendModes = {
      svg::MixBlendMode::Normal,     svg::MixBlendMode::Multiply,    svg::MixBlendMode::Screen,
      svg::MixBlendMode::Overlay,    svg::MixBlendMode::Darken,      svg::MixBlendMode::Lighten,
      svg::MixBlendMode::ColorDodge, svg::MixBlendMode::ColorBurn,   svg::MixBlendMode::HardLight,
      svg::MixBlendMode::SoftLight,  svg::MixBlendMode::Difference,  svg::MixBlendMode::Exclusion,
      svg::MixBlendMode::Hue,        svg::MixBlendMode::Saturation,  svg::MixBlendMode::Color,
      svg::MixBlendMode::Luminosity, svg::MixBlendMode::PlusLighter,
  };
  if (bm >= 0 && static_cast<std::size_t>(bm) < kBlendModes.size()) {
    return kBlendModes[static_cast<std::size_t>(bm)];
  }
  return svg::MixBlendMode::Normal;
}

std::optional<Box2d> BuildCenteredBox(const Vector2d& center, const Vector2d& size) {
  if (!IsFinitePoint(center) || !IsFinitePoint(size) || size.x <= 0.0 || size.y <= 0.0) {
    return std::nullopt;
  }
  const Vector2d topLeft = center - size * 0.5;
  const Vector2d bottomRight = center + size * 0.5;
  if (!IsFinitePoint(topLeft) || !IsFinitePoint(bottomRight)) {
    return std::nullopt;
  }
  return Box2d(topLeft, bottomRight);
}

Path ApplyShapeDirection(Path path, int direction) {
  // SPEC: Lottie Animation Format (Shapes): direction 3 reverses contour winding.
  return (direction == 3 && !path.empty()) ? path.reversed() : path;
}

constexpr double kArcKappa = 0.5522847498307936;

Path BuildRectPath(const ShapeRect& rect, double frame) {
  const std::optional<Box2d> box =
      BuildCenteredBox(EvaluateVector2(rect.position, frame), EvaluateVector2(rect.size, frame));
  if (!box.has_value()) {
    return Path();
  }
  const double l = box->topLeft.x;
  const double t = box->topLeft.y;
  const double r = box->bottomRight.x;
  const double b = box->bottomRight.y;
  const double radius = std::max(0.0, EvaluateScalar(rect.roundness, frame));
  PathBuilder builder;
  // SPEC: Lottie rectangles start clockwise from top-right (not top-left) for trim origins.
  if (std::isfinite(radius) && radius > 0.0) {
    const double rad = std::min({radius, box->width() * 0.5, box->height() * 0.5});
    const double c = rad * kArcKappa;
    builder.moveTo({r, t + rad})
        .lineTo({r, b - rad})
        .curveTo({r, b - rad + c}, {r - rad + c, b}, {r - rad, b})
        .lineTo({l + rad, b})
        .curveTo({l + rad - c, b}, {l, b - rad + c}, {l, b - rad})
        .lineTo({l, t + rad})
        .curveTo({l, t + rad - c}, {l + rad - c, t}, {l + rad, t})
        .lineTo({r - rad, t})
        .curveTo({r - rad + c, t}, {r, t + rad - c}, {r, t + rad})
        .closePath();
  } else {
    builder.moveTo({r, t}).lineTo({r, b}).lineTo({l, b}).lineTo({l, t}).closePath();
  }
  return ApplyShapeDirection(builder.build(), rect.direction);
}

Path BuildEllipsePath(const ShapeEllipse& ellipse, double frame) {
  const std::optional<Box2d> box = BuildCenteredBox(EvaluateVector2(ellipse.position, frame),
                                                    EvaluateVector2(ellipse.size, frame));
  if (!box.has_value()) {
    return Path();
  }
  const double cx = (box->topLeft.x + box->bottomRight.x) * 0.5;
  const double cy = (box->topLeft.y + box->bottomRight.y) * 0.5;
  const double rx = box->width() * 0.5;
  const double ry = box->height() * 0.5;
  const double kx = rx * kArcKappa;
  const double ky = ry * kArcKappa;
  // SPEC: Lottie ellipses start clockwise from the top vertex (not rightmost) for trim origins.
  PathBuilder builder;
  builder.moveTo({cx, cy - ry})
      .curveTo({cx + kx, cy - ry}, {cx + rx, cy - ky}, {cx + rx, cy})
      .curveTo({cx + rx, cy + ky}, {cx + kx, cy + ry}, {cx, cy + ry})
      .curveTo({cx - kx, cy + ry}, {cx - rx, cy + ky}, {cx - rx, cy})
      .curveTo({cx - rx, cy - ky}, {cx - kx, cy - ry}, {cx, cy - ry})
      .closePath();
  return ApplyShapeDirection(builder.build(), ellipse.direction);
}

std::optional<std::size_t> ResolvePolyStarVertices(const ShapePolyStar& star, bool isStar,
                                                   double frame, std::size_t maxVertices) {
  const double rawPoints = EvaluateScalar(star.points, frame);
  const std::size_t minVertices = isStar ? 6u : 3u;
  if (!std::isfinite(rawPoints) || rawPoints < 3.0 || maxVertices < minVertices) {
    return std::nullopt;
  }
  const std::size_t maxAllowedLong = static_cast<std::size_t>(std::numeric_limits<long>::max());
  const std::size_t cappedVertices = std::min(maxVertices, maxAllowedLong);
  const std::size_t maxSides = isStar ? (cappedVertices / 2u) : cappedVertices;
  const double clampedPoints = std::min(rawPoints, static_cast<double>(maxSides));
  const std::size_t pointCount = static_cast<std::size_t>(std::lround(clampedPoints));
  return isStar ? pointCount * 2u : pointCount;
}

struct PolyStarVertex {
  Vector2d point;
  Vector2d tangent;
  double handleLen = 0.0;
};

double SafeRoundnessFraction(double rawPercent) {
  return std::isfinite(rawPercent) ? std::clamp(rawPercent / 100.0, -1.0, 1.0) : 0.0;
}

void AppendPolyStarEdge(PathBuilder& builder, const PolyStarVertex& prev,
                        const PolyStarVertex& cur) {
  if (prev.handleLen == 0.0 && cur.handleLen == 0.0) {
    builder.lineTo(cur.point);
    return;
  }
  const Vector2d c1 = prev.point + prev.tangent * prev.handleLen;
  const Vector2d c2 = cur.point - cur.tangent * cur.handleLen;
  if (IsFinitePoint(c1) && IsFinitePoint(c2)) {
    builder.curveTo(c1, c2, cur.point);
  } else {
    builder.lineTo(cur.point);
  }
}

std::vector<PolyStarVertex> BuildPolyStarVertices(const ShapePolyStar& star, bool isStar,
                                                  std::size_t vertexCount, const Vector2d& center,
                                                  double outerR, double innerR, double frame) {
  const double outerRound = SafeRoundnessFraction(EvaluateScalar(star.outerRoundness, frame));
  const double innerRound = SafeRoundnessFraction(EvaluateScalar(star.innerRoundness, frame));
  const double magic = isStar ? 0.47829039 : 0.25;
  const double startAngle = DegreesToRadians(EvaluateScalar(star.rotationDeg, frame)) - (kPi * 0.5);
  std::vector<PolyStarVertex> vertices;
  vertices.reserve(vertexCount);
  for (std::size_t i = 0; i < vertexCount; ++i) {
    const double angle =
        startAngle + (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(vertexCount);
    const bool isInner = isStar && (i % 2u == 1u);
    const double radius = isInner ? innerR : outerR;
    const Vector2d pt(center.x + std::cos(angle) * radius, center.y + std::sin(angle) * radius);
    if (!IsFinitePoint(pt)) {
      return {};
    }
    const double roundFrac = isInner ? innerRound : outerRound;
    const double handleLen =
        (2.0 * kPi * radius * roundFrac * magic) / static_cast<double>(vertexCount);
    vertices.push_back(PolyStarVertex{pt, Vector2d(-std::sin(angle), std::cos(angle)), handleLen});
  }
  return vertices;
}

bool HasPolyStarRoundness(const ShapePolyStar& star, bool isStar, double frame) {
  return SafeRoundnessFraction(EvaluateScalar(star.outerRoundness, frame)) != 0.0 ||
         (isStar && SafeRoundnessFraction(EvaluateScalar(star.innerRoundness, frame)) != 0.0);
}

std::size_t SaturatingPathPointBudget(std::size_t maxVertices) {
  constexpr std::size_t kMaxBudget = std::numeric_limits<std::size_t>::max();
  if (maxVertices > (kMaxBudget - 1u) / 3u) {
    return kMaxBudget;
  }
  return maxVertices * 3u + 1u;
}

Path BuildPolyStarPath(const ShapePolyStar& star, double frame, std::size_t maxVertices) {
  const bool isStar = (star.starType == 1);
  const std::optional<std::size_t> vertexCount =
      ResolvePolyStarVertices(star, isStar, frame, maxVertices);
  const double outerR = std::max(0.0, EvaluateScalar(star.outerRadius, frame));
  const double innerR = std::max(0.0, EvaluateScalar(star.innerRadius, frame));
  const Vector2d center = EvaluateVector2(star.position, frame);
  if (!vertexCount.has_value() || !IsFinitePoint(center) || !std::isfinite(outerR) ||
      !std::isfinite(innerR)) {
    return Path();
  }
  const std::vector<PolyStarVertex> vertices =
      BuildPolyStarVertices(star, isStar, *vertexCount, center, outerR, innerR, frame);
  if (vertices.empty()) {
    return Path();
  }
  const bool hasCurve = HasPolyStarRoundness(star, isStar, frame);
  PathBuilder builder(hasCurve ? SaturatingPathPointBudget(*vertexCount) : maxVertices);
  builder.moveTo(vertices.front().point);
  for (std::size_t i = 1; i < vertices.size(); ++i) {
    AppendPolyStarEdge(builder, vertices[i - 1u], vertices[i]);
  }
  if (hasCurve) {
    AppendPolyStarEdge(builder, vertices.back(), vertices.front());
  }
  builder.closePath();
  return builder.exceededMaximumPoints() ? Path()
                                         : ApplyShapeDirection(builder.build(), star.direction);
}

bool AppendBezierSegment(PathBuilder& builder, const BezierShape& bezier, std::size_t i) {
  const std::size_t count = bezier.vertices.size();
  const std::size_t next = (i + 1u) % count;
  const Vector2d& start = bezier.vertices[i];
  const Vector2d& end = bezier.vertices[next];
  const Vector2d outTan = i < bezier.outTangents.size() ? bezier.outTangents[i] : Vector2d::Zero();
  const Vector2d inTan =
      next < bezier.inTangents.size() ? bezier.inTangents[next] : Vector2d::Zero();
  if (!IsFinitePoint(end)) {
    return false;
  }
  if (outTan.lengthSquared() == 0.0 && inTan.lengthSquared() == 0.0) {
    builder.lineTo(end);
    return true;
  }
  const Vector2d c1 = start + outTan;
  const Vector2d c2 = end + inTan;
  if (!IsFinitePoint(c1) || !IsFinitePoint(c2)) {
    return false;
  }
  builder.curveTo(c1, c2, end);
  return true;
}

Path BuildBezierPathFromShape(const BezierShape& bezier, std::size_t maxVertices,
                              int direction = 1) {
  const std::size_t count = bezier.vertices.size();
  if (count == 0 || !IsFinitePoint(bezier.vertices[0])) {
    return Path();
  }
  PathBuilder builder(SaturatingPathPointBudget(maxVertices));
  builder.moveTo(bezier.vertices[0]);
  const std::size_t segmentCount = bezier.closed ? count : (count - 1u);
  for (std::size_t i = 0; i < segmentCount; ++i) {
    if (!AppendBezierSegment(builder, bezier, i)) {
      return Path();
    }
  }
  if (bezier.closed) {
    builder.closePath();
  }
  return builder.exceededMaximumPoints() ? Path() : ApplyShapeDirection(builder.build(), direction);
}

Path BuildCompoundPath(std::span<const Path> paths) {
  PathBuilder builder;
  for (const Path& path : paths) {
    if (!path.empty()) {
      builder.addPath(path);
    }
  }
  return builder.build();
}

struct RenderContext {
  svg::RendererInterface& renderer;
  const AnimationData& data;
  Box2d compBounds;
  std::size_t drawCallsUsed = 0;
  std::size_t collectedPathPoints = 0;
  std::size_t emittedPathPoints = 0;
  std::size_t maxEmittedPathPoints = 1024u * 1024u;
  std::size_t precompDepth = 0;
  std::size_t layerVisits = 0;
  std::size_t maxLayerVisits = 4096u;
  std::size_t repeaterIterations = 0;
  std::size_t maxRepeaterIterations = 1024u;
  bool limitHit = false;

  bool consumeDrawCall() {
    if (drawCallsUsed >= data.maxDrawCallsPerFrame) {
      limitHit = true;
      return false;
    }
    ++drawCallsUsed;
    return true;
  }

  bool consumeCollectedPoints(std::size_t points) {
    if (points > maxEmittedPathPoints || collectedPathPoints > maxEmittedPathPoints - points) {
      limitHit = true;
      return false;
    }
    collectedPathPoints += points;
    return true;
  }

  bool consumePathPoints(std::size_t points) {
    if (points > maxEmittedPathPoints || emittedPathPoints > maxEmittedPathPoints - points) {
      limitHit = true;
      return false;
    }
    emittedPathPoints += points;
    return true;
  }
};

svg::StrokeLinecap ConvertLineCap(LottieLineCap cap) {
  switch (cap) {
    case LottieLineCap::Butt: return svg::StrokeLinecap::Butt;
    case LottieLineCap::Round: return svg::StrokeLinecap::Round;
    case LottieLineCap::Square: return svg::StrokeLinecap::Square;
  }
  return svg::StrokeLinecap::Round;
}

svg::StrokeLinejoin ConvertLineJoin(LottieLineJoin join) {
  switch (join) {
    case LottieLineJoin::Miter: return svg::StrokeLinejoin::Miter;
    case LottieLineJoin::Round: return svg::StrokeLinejoin::Round;
    case LottieLineJoin::Bevel: return svg::StrokeLinejoin::Bevel;
  }
  return svg::StrokeLinejoin::Round;
}

FillRule ConvertFillRule(LottieFillRule rule) {
  return rule == LottieFillRule::EvenOdd ? FillRule::EvenOdd : FillRule::NonZero;
}

void AppendStrokeDashes(const std::vector<DashItem>& dashes, double frame,
                        svg::StrokeParams& strokeParams) {
  for (const DashItem& dash : dashes) {
    const double val = EvaluateScalar(dash.value, frame);
    if (!std::isfinite(val)) {
      continue;
    }
    if (dash.type == 'o') {
      strokeParams.dashOffset = val;
    } else if (val < 0.0) {
      strokeParams.dashArray.clear();
      return;
    } else {
      strokeParams.dashArray.push_back(val);
    }
  }
}

struct ColorStopEntry {
  double offset = 0.0;
  Color4d color;
};

struct AlphaStopEntry {
  double offset = 0.0;
  double alpha = 1.0;
};

std::vector<ColorStopEntry> ExtractColorStops(const std::vector<double>& raw,
                                              std::size_t colorCount) {
  std::vector<ColorStopEntry> stops;
  stops.reserve(colorCount);
  for (std::size_t i = 0; i < colorCount; ++i) {
    const double rawOff = raw[i * 4u];
    const double off = std::isfinite(rawOff) ? std::clamp(rawOff, 0.0, 1.0) : 0.0;
    stops.push_back({off, Color4d{raw[i * 4u + 1u], raw[i * 4u + 2u], raw[i * 4u + 3u], 1.0}});
  }
  std::stable_sort(stops.begin(), stops.end(),
                   [](const auto& a, const auto& b) { return a.offset < b.offset; });
  return stops;
}

std::vector<AlphaStopEntry> ExtractAlphaStops(const std::vector<double>& raw,
                                              std::size_t alphaStart) {
  std::vector<AlphaStopEntry> stops;
  if (raw.size() <= alphaStart) {
    return stops;
  }
  const std::size_t pairCount = (raw.size() - alphaStart) / 2u;
  stops.reserve(pairCount);
  for (std::size_t i = 0; i < pairCount; ++i) {
    const double rawOff = raw[alphaStart + i * 2u];
    const double off = std::isfinite(rawOff) ? std::clamp(rawOff, 0.0, 1.0) : 0.0;
    const double rawA = raw[alphaStart + i * 2u + 1u];
    const double alpha = std::isfinite(rawA) ? std::clamp(rawA, 0.0, 1.0) : 1.0;
    stops.push_back({off, alpha});
  }
  std::stable_sort(stops.begin(), stops.end(),
                   [](const auto& a, const auto& b) { return a.offset < b.offset; });
  return stops;
}

Color4d InterpolateColorStops(const std::vector<ColorStopEntry>& stops, double offset) {
  if (stops.empty()) {
    return Color4d{};
  }
  if (offset <= stops.front().offset) {
    return stops.front().color;
  }
  for (std::size_t i = 1; i < stops.size(); ++i) {
    if (offset <= stops[i].offset) {
      const double span = stops[i].offset - stops[i - 1u].offset;
      const double t = span > 1e-9 ? (offset - stops[i - 1u].offset) / span : 1.0;
      const Color4d& p = stops[i - 1u].color;
      const Color4d& c = stops[i].color;
      return Color4d{p.r + (c.r - p.r) * t, p.g + (c.g - p.g) * t, p.b + (c.b - p.b) * t, 1.0};
    }
  }
  return stops.back().color;
}

double InterpolateAlphaStops(const std::vector<AlphaStopEntry>& stops, double offset) {
  if (stops.empty()) {
    return 1.0;
  }
  if (offset <= stops.front().offset) {
    return stops.front().alpha;
  }
  for (std::size_t i = 1; i < stops.size(); ++i) {
    if (offset <= stops[i].offset) {
      const double span = stops[i].offset - stops[i - 1u].offset;
      const double t = span > 1e-9 ? (offset - stops[i - 1u].offset) / span : 1.0;
      return std::clamp(stops[i - 1u].alpha + (stops[i].alpha - stops[i - 1u].alpha) * t, 0.0, 1.0);
    }
  }
  return stops.back().alpha;
}

template <typename StopT>
std::pair<std::size_t, std::size_t> AdvanceStopCluster(const std::vector<StopT>& stops,
                                                       std::size_t& cursor, double targetOffset) {
  const std::size_t start = cursor;
  while (cursor < stops.size() && std::abs(stops[cursor].offset - targetOffset) <= 1e-9) {
    ++cursor;
  }
  return {start, cursor};
}

double NextMergedOffset(const std::vector<ColorStopEntry>& colors, std::size_t ci,
                        const std::vector<AlphaStopEntry>& alphas, std::size_t ai) {
  if (ci >= colors.size()) {
    return alphas[ai].offset;
  }
  if (ai >= alphas.size()) {
    return colors[ci].offset;
  }
  return std::min(colors[ci].offset, alphas[ai].offset);
}

svg::GradientStop MakeGradientStop(double offset, const Color4d& color, double clampedOpacity) {
  const double safeAlpha = std::isfinite(color.a) ? std::clamp(color.a, 0.0, 1.0) : 1.0;
  return svg::GradientStop{
      .offset = static_cast<float>(offset),
      .color = css::Color(ToRgba(Color4d{color.r, color.g, color.b, 1.0}, 1.0)),
      .opacity = static_cast<float>(safeAlpha * clampedOpacity),
  };
}

void AppendMergedGradientStopCluster(const std::vector<ColorStopEntry>& colors,
                                     const std::vector<AlphaStopEntry>& alphas, double offset,
                                     double clampedOpacity, std::size_t maxTotalStops,
                                     std::size_t& ci, std::size_t& ai,
                                     std::vector<svg::GradientStop>& merged) {
  const auto [c0, c1] = AdvanceStopCluster(colors, ci, offset);
  const auto [a0, a1] = AdvanceStopCluster(alphas, ai, offset);
  Color4d firstColor = (c0 < c1) ? colors[c0].color : InterpolateColorStops(colors, offset);
  firstColor.a = (a0 < a1) ? alphas[a0].alpha : InterpolateAlphaStops(alphas, offset);
  merged.push_back(MakeGradientStop(offset, firstColor, clampedOpacity));
  if (((c1 - c0) > 1u || (a1 - a0) > 1u) && merged.size() < maxTotalStops) {
    Color4d lastColor = (c0 < c1) ? colors[c1 - 1u].color : firstColor;
    lastColor.a = (a0 < a1) ? alphas[a1 - 1u].alpha : firstColor.a;
    merged.push_back(MakeGradientStop(offset, lastColor, clampedOpacity));
  }
}

std::vector<svg::GradientStop> BuildMergedGradientStops(const std::vector<double>& raw,
                                                        std::size_t colorCount,
                                                        std::size_t alphaStart, double opacity,
                                                        std::size_t maxTotalStops) {
  const std::vector<ColorStopEntry> colors = ExtractColorStops(raw, colorCount);
  const std::vector<AlphaStopEntry> alphas = ExtractAlphaStops(raw, alphaStart);
  const double clampedOpacity = std::isfinite(opacity) ? std::clamp(opacity, 0.0, 1.0) : 0.0;
  std::vector<svg::GradientStop> merged;
  merged.reserve(std::min(colors.size() + alphas.size(), maxTotalStops));
  std::size_t ci = 0;
  std::size_t ai = 0;
  while ((ci < colors.size() || ai < alphas.size()) && merged.size() < maxTotalStops) {
    const double off = NextMergedOffset(colors, ci, alphas, ai);
    AppendMergedGradientStopCluster(colors, alphas, off, clampedOpacity, maxTotalStops, ci, ai,
                                    merged);
  }
  return merged;
}

std::shared_ptr<const svg::InlineGradient> BuildInlineGradient(
    LottieGradientType type, const Property<Vector2d>& startProp, const Property<Vector2d>& endProp,
    const Property<double>& hLenProp, const Property<double>& hAngleProp,
    const GradientStops& stopsProp, double frame, double opacity, std::size_t maxStops) {
  const std::vector<double> raw = EvaluateDoubles(stopsProp.data, frame);
  const std::size_t colorCount = std::min(stopsProp.colorCount, maxStops);
  if (colorCount == 0 || raw.size() < colorCount * 4u) {
    return nullptr;
  }
  auto gradient = std::make_shared<svg::InlineGradient>();
  const Vector2d start = EvaluateVector2(startProp, frame);
  const Vector2d end = EvaluateVector2(endProp, frame);
  if (!IsFinitePoint(start) || !IsFinitePoint(end)) {
    return nullptr;
  }
  gradient->start = start;
  gradient->end = end;
  if (type == LottieGradientType::Radial) {
    gradient->type = svg::InlineGradient::Type::Radial;
    const Vector2d delta = end - start;
    const double radius = delta.length();
    if (!std::isfinite(radius)) {
      return nullptr;
    }
    const double angle =
        std::atan2(delta.y, delta.x) + DegreesToRadians(EvaluateScalar(hAngleProp, frame));
    const double dist = std::clamp(EvaluateScalar(hLenProp, frame) / 100.0, -0.99, 0.99) * radius;
    gradient->radius = radius;
    gradient->focal = start + Vector2d(std::cos(angle) * dist, std::sin(angle) * dist);
    if (!IsFinitePoint(gradient->focal)) {
      return nullptr;
    }
    gradient->focalRadius = 0.0;
  }
  const std::size_t alphaStart = colorCount * 4u;
  const std::size_t maxTotalStops =
      maxStops <= std::numeric_limits<std::size_t>::max() / 2u ? maxStops * 2u : maxStops;
  gradient->stops = BuildMergedGradientStops(raw, colorCount, alphaStart, opacity, maxTotalStops);
  return gradient;
}

void DrawFillPaint(RenderContext& ctx, const Path& compound, FillRule rule, int blendMode,
                   const svg::components::ResolvedPaintServer& fillServer) {
  const svg::MixBlendMode blend = ConvertBlendMode(blendMode);
  const bool isolate = blend != svg::MixBlendMode::Normal;
  if (isolate) {
    ctx.renderer.pushIsolatedLayer(1.0, blend);
  }
  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = fillServer;
  paint.stroke = svg::PaintServer::None{};
  paint.drawFillComponent = true;
  paint.drawStrokeComponent = false;
  ctx.renderer.setPaint(paint);
  svg::PathShape shape;
  shape.path = &compound;
  shape.fillRule = rule;
  ctx.renderer.drawPath(shape, svg::StrokeParams{});
  if (isolate) {
    ctx.renderer.popIsolatedLayer();
  }
}

void DrawStrokePaint(RenderContext& ctx, const Path& compound,
                     const svg::StrokeParams& strokeParams, int blendMode,
                     const svg::components::ResolvedPaintServer& strokeServer) {
  const svg::MixBlendMode blend = ConvertBlendMode(blendMode);
  const bool isolate = blend != svg::MixBlendMode::Normal;
  if (isolate) {
    ctx.renderer.pushIsolatedLayer(1.0, blend);
  }
  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = svg::PaintServer::None{};
  paint.stroke = strokeServer;
  paint.strokeParams = strokeParams;
  paint.drawFillComponent = false;
  paint.drawStrokeComponent = true;
  ctx.renderer.setPaint(paint);
  svg::PathShape shape;
  shape.path = &compound;
  ctx.renderer.drawPath(shape, strokeParams);
  if (isolate) {
    ctx.renderer.popIsolatedLayer();
  }
}

struct CollectedScope {
  std::vector<Path> paths;
  std::vector<std::size_t> itemIndices;
  std::vector<std::size_t> orderIndices;
  double opacity = 1.0;
};

struct ScopeCollector {
  std::vector<CollectedScope> scopes;
  std::unordered_map<std::size_t, std::size_t> indexByScopeId;
  std::size_t nextScopeId = 0;
  std::size_t nextOrderIndex = 0;
  std::size_t currentItemIndex = 0;

  void append(std::size_t scopeId, double opacity, Path path) {
    auto [it, inserted] = indexByScopeId.emplace(scopeId, scopes.size());
    if (inserted) {
      scopes.push_back(CollectedScope{.opacity = opacity});
    }
    CollectedScope& scope = scopes[it->second];
    scope.paths.push_back(std::move(path));
    scope.itemIndices.push_back(currentItemIndex);
    scope.orderIndices.push_back(nextOrderIndex++);
  }
};

struct OrderedPath {
  std::size_t orderIndex = 0;
  std::size_t scopeIndex = 0;
  std::size_t itemIndex = 0;
  Path path;
};

struct TrailingTrim {
  const ShapeTrimPath* trim = nullptr;
  double partOffset = 0.0;
  double totalLength = 0.0;
  Transform2d measureFromLocal;
  bool hasGlobalWindow = false;
};

struct TrimSnapshot {
  const ShapeTrimPath* trim = nullptr;
  std::size_t appliesAfterItem = 0;
  std::vector<double> prefixLengths;
  double totalLength = 0.0;
  double outerPartOffset = 0.0;
  Transform2d outerMeasureFromLocal;
  bool hasGlobalWindow = false;
};

std::vector<OrderedPath> FlattenCollectorInOrder(ScopeCollector& collector) {
  std::vector<OrderedPath> ordered;
  for (std::size_t s = 0; s < collector.scopes.size(); ++s) {
    CollectedScope& scope = collector.scopes[s];
    for (std::size_t k = 0; k < scope.paths.size(); ++k) {
      ordered.push_back(OrderedPath{
          .orderIndex = scope.orderIndices[k],
          .scopeIndex = s,
          .itemIndex = scope.itemIndices[k],
          .path = std::move(scope.paths[k]),
      });
    }
    scope.paths.clear();
    scope.itemIndices.clear();
    scope.orderIndices.clear();
  }
  std::sort(ordered.begin(), ordered.end(),
            [](const OrderedPath& a, const OrderedPath& b) { return a.orderIndex < b.orderIndex; });
  return ordered;
}

void DrawFill(RenderContext& ctx, const Path& compound, const ShapeFill& fill, double frame) {
  const double opacity = std::clamp(EvaluateScalar(fill.opacityPercent, frame) / 100.0, 0.0, 1.0);
  if (fill.hidden || compound.empty() || opacity <= 0.0 || !ctx.consumeDrawCall()) {
    return;
  }
  const svg::PaintServer::Solid solid(
      css::Color(ToRgba(EvaluateColor(fill.color, frame), opacity)));
  DrawFillPaint(ctx, compound, ConvertFillRule(fill.fillRule), fill.blendMode, solid);
}

void DrawGradientFill(RenderContext& ctx, const Path& compound, const ShapeGradientFill& fill,
                      double frame) {
  const double opacity = std::clamp(EvaluateScalar(fill.opacityPercent, frame) / 100.0, 0.0, 1.0);
  if (fill.hidden || compound.empty() || opacity <= 0.0) {
    return;
  }
  const auto gradient = BuildInlineGradient(fill.type, fill.startPoint, fill.endPoint,
                                            fill.highlightLength, fill.highlightAngleDeg,
                                            fill.stops, frame, opacity, ctx.data.maxGradientStops);
  if (!gradient || !ctx.consumeDrawCall()) {
    return;
  }
  DrawFillPaint(ctx, compound, ConvertFillRule(fill.fillRule), fill.blendMode, gradient);
}

svg::StrokeParams MakeStrokeParams(double width, LottieLineCap cap, LottieLineJoin join,
                                   double miterLimit, const std::vector<DashItem>& dashes,
                                   double frame) {
  svg::StrokeParams strokeParams;
  strokeParams.strokeWidth = width;
  strokeParams.lineCap = ConvertLineCap(cap);
  strokeParams.lineJoin = ConvertLineJoin(join);
  strokeParams.miterLimit = miterLimit;
  AppendStrokeDashes(dashes, frame, strokeParams);
  return strokeParams;
}

void DrawStroke(RenderContext& ctx, const Path& compound, const ShapeStroke& stroke, double frame) {
  const double width = EvaluateScalar(stroke.width, frame);
  const double opacity = std::clamp(EvaluateScalar(stroke.opacityPercent, frame) / 100.0, 0.0, 1.0);
  if (stroke.hidden || compound.empty() || width <= 0.0 || !std::isfinite(width) ||
      opacity <= 0.0 || !ctx.consumeDrawCall()) {
    return;
  }
  const svg::StrokeParams strokeParams = MakeStrokeParams(width, stroke.lineCap, stroke.lineJoin,
                                                          stroke.miterLimit, stroke.dashes, frame);
  const svg::PaintServer::Solid solid(
      css::Color(ToRgba(EvaluateColor(stroke.color, frame), opacity)));
  DrawStrokePaint(ctx, compound, strokeParams, stroke.blendMode, solid);
}

void DrawGradientStroke(RenderContext& ctx, const Path& compound, const ShapeGradientStroke& stroke,
                        double frame) {
  const double width = EvaluateScalar(stroke.width, frame);
  const double opacity = std::clamp(EvaluateScalar(stroke.opacityPercent, frame) / 100.0, 0.0, 1.0);
  if (stroke.hidden || compound.empty() || width <= 0.0 || !std::isfinite(width) ||
      opacity <= 0.0) {
    return;
  }
  const auto gradient = BuildInlineGradient(
      stroke.type, stroke.startPoint, stroke.endPoint, stroke.highlightLength,
      stroke.highlightAngleDeg, stroke.stops, frame, opacity, ctx.data.maxGradientStops);
  if (!gradient || !ctx.consumeDrawCall()) {
    return;
  }
  const svg::StrokeParams strokeParams = MakeStrokeParams(width, stroke.lineCap, stroke.lineJoin,
                                                          stroke.miterLimit, stroke.dashes, frame);
  DrawStrokePaint(ctx, compound, strokeParams, stroke.blendMode, gradient);
}

struct RenderEntry {
  enum class Kind : std::uint8_t { Fill, Stroke, GradientFill, GradientStroke, Group, Repeater };
  Kind kind = Kind::Fill;
  std::size_t itemIndex = 0;
  std::size_t scopeCount = 0;
};

void RenderShapeItems(RenderContext& ctx, std::span<const ShapeItem> items, double frame,
                      std::span<const TrailingTrim> trailingTrims = {});

void RenderShapeGroup(RenderContext& ctx, const ShapeGroup& group, double frame,
                      std::span<const TrailingTrim> trailingTrims = {}) {
  const double groupOpacity = EvaluateOpacity(group.transform, frame);
  if (group.hidden || groupOpacity <= 0.0) {
    return;
  }
  const svg::MixBlendMode blend = ConvertBlendMode(group.blendMode);
  const bool isolate = (groupOpacity < 1.0 || blend != svg::MixBlendMode::Normal);
  ctx.renderer.pushTransform(EvaluateTransform(group.transform, frame));
  if (isolate) {
    ctx.renderer.pushIsolatedLayer(groupOpacity, blend);
  }
  RenderShapeItems(ctx, group.items, frame, trailingTrims);
  if (isolate) {
    ctx.renderer.popIsolatedLayer();
  }
  ctx.renderer.popTransform();
}

void AppendCollectedPath(RenderContext& ctx, Path built, const Transform2d& enclosingFromLocal,
                         double opacity, std::size_t scopeId, ScopeCollector& collector) {
  if (built.empty() || opacity <= 0.0) {
    return;
  }
  Path transformed = built.transformed(enclosingFromLocal);
  const bool finite =
      std::all_of(transformed.points().begin(), transformed.points().end(), IsFinitePoint);
  if (!finite) {
    return;
  }
  // INVARIANT: Charge collected points before retaining paths so paintless layers stay bounded.
  if (!ctx.consumeCollectedPoints(transformed.points().size())) {
    return;
  }
  collector.append(scopeId, opacity, std::move(transformed));
}

bool TryCollectGeometry(RenderContext& ctx, const ShapeItem& item, double frame,
                        const Transform2d& enclosingFromLocal, double opacity, std::size_t scopeId,
                        ScopeCollector& collector) {
  Path built;
  if (const auto* rect = std::get_if<ShapeRect>(&item)) {
    built = BuildRectPath(*rect, frame);
  } else if (const auto* ellipse = std::get_if<ShapeEllipse>(&item)) {
    built = BuildEllipsePath(*ellipse, frame);
  } else if (const auto* star = std::get_if<ShapePolyStar>(&item)) {
    built = BuildPolyStarPath(*star, frame, ctx.data.maxVerticesPerShape);
  } else if (const auto* path = std::get_if<ShapePath>(&item)) {
    built = BuildBezierPathFromShape(EvaluateBezier(path->path, frame),
                                     ctx.data.maxVerticesPerShape, path->direction);
  } else {
    return false;
  }
  AppendCollectedPath(ctx, std::move(built), enclosingFromLocal, opacity, scopeId, collector);
  return true;
}

void ApplyTrimToCollector(RenderContext& ctx, const ShapeTrimPath& trim, double frame,
                          ScopeCollector& collector);
void CollectRepeatedPrefixGeometry(RenderContext& ctx,
                                   const std::vector<CollectedScope>& baseScopes,
                                   const ShapeRepeater& rep, double frame,
                                   ScopeCollector& outCollector);
void CollectGroupGeometry(RenderContext& ctx, const ShapeGroup& group, double frame,
                          const Transform2d& enclosingFromParent, double enclosingOpacity,
                          std::size_t enclosingScopeId, ScopeCollector& collector);

void CollectShapeItemsInto(RenderContext& ctx, std::span<const ShapeItem> items, double frame,
                           ScopeCollector& outCollector) {
  const Transform2d enclosingFromLocal;
  for (std::size_t i = 0; i < items.size() && !ctx.limitHit; ++i) {
    outCollector.currentItemIndex = i;
    const ShapeItem& item = items[i];
    if (TryCollectGeometry(ctx, item, frame, enclosingFromLocal, 1.0, 0u, outCollector)) {
      continue;
    }
    if (const auto* trim = std::get_if<ShapeTrimPath>(&item)) {
      ApplyTrimToCollector(ctx, *trim, frame, outCollector);
      continue;
    }
    if (const auto* rep = std::get_if<ShapeRepeater>(&item); rep != nullptr && !rep->hidden) {
      ScopeCollector repeated;
      repeated.currentItemIndex = i;
      CollectRepeatedPrefixGeometry(ctx, outCollector.scopes, *rep, frame, repeated);
      outCollector = std::move(repeated);
      continue;
    }
    if (const auto* subGroup = std::get_if<std::unique_ptr<ShapeGroup>>(&item);
        subGroup != nullptr && *subGroup != nullptr) {
      CollectGroupGeometry(ctx, **subGroup, frame, enclosingFromLocal, 1.0, 0u, outCollector);
    }
  }
}

std::size_t ResolveMergedGroupScopeId(std::size_t scopeIndex, double localScopeOpacity,
                                      std::size_t groupScopeId, ScopeCollector& collector,
                                      std::unordered_map<std::size_t, std::size_t>& mergedIds) {
  if (localScopeOpacity >= 1.0) {
    return groupScopeId;
  }
  auto [it, inserted] = mergedIds.emplace(scopeIndex, 0u);
  if (inserted) {
    it->second = ++collector.nextScopeId;
  }
  return it->second;
}

void CollectGroupGeometry(RenderContext& ctx, const ShapeGroup& group, double frame,
                          const Transform2d& enclosingFromParent, double enclosingOpacity,
                          std::size_t enclosingScopeId, ScopeCollector& collector) {
  const double localOpacity = EvaluateOpacity(group.transform, frame);
  const double groupOpacity = enclosingOpacity * localOpacity;
  if (group.hidden || groupOpacity <= 0.0 || ctx.limitHit) {
    return;
  }
  const Transform2d enclosingFromGroup =
      EvaluateTransform(group.transform, frame) * enclosingFromParent;
  if (!IsFiniteTransform(enclosingFromGroup)) {
    return;
  }
  // INVARIANT: Collect in group-local coordinates so subgroup modifiers transform identically.
  ScopeCollector localCollector;
  CollectShapeItemsInto(ctx, group.items, frame, localCollector);
  const std::size_t groupScopeId =
      (localOpacity < 1.0) ? ++collector.nextScopeId : enclosingScopeId;
  std::unordered_map<std::size_t, std::size_t> mergedScopeIds;
  for (OrderedPath& entry : FlattenCollectorInOrder(localCollector)) {
    if (ctx.limitHit) {
      return;
    }
    const double localScopeOpacity = localCollector.scopes[entry.scopeIndex].opacity;
    const std::size_t mergedScopeId = ResolveMergedGroupScopeId(
        entry.scopeIndex, localScopeOpacity, groupScopeId, collector, mergedScopeIds);
    AppendCollectedPath(ctx, std::move(entry.path), enclosingFromGroup,
                        groupOpacity * localScopeOpacity, mergedScopeId, collector);
  }
}

std::uint64_t ScopeCacheKey(std::size_t scopeIndex, std::size_t pathCount) {
  return (static_cast<std::uint64_t>(scopeIndex) << 32u) | static_cast<std::uint64_t>(pathCount);
}

const Path* GetOrBuildCompound(RenderContext& ctx, const std::vector<Path>& scopePaths,
                               std::size_t scopeIndex, std::size_t pathCount,
                               std::unordered_map<std::uint64_t, Path>& cache) {
  if (pathCount == 0) {
    return nullptr;
  }
  const std::uint64_t key = ScopeCacheKey(scopeIndex, pathCount);
  const auto it = cache.find(key);
  if (it != cache.end()) {
    return &it->second;
  }
  std::size_t pointsNeeded = 0;
  for (std::size_t i = 0; i < pathCount; ++i) {
    const std::size_t pathPoints = scopePaths[i].points().size();
    if (pathPoints > ctx.maxEmittedPathPoints - pointsNeeded) {
      ctx.limitHit = true;
      return nullptr;
    }
    pointsNeeded += pathPoints;
  }
  if (!ctx.consumePathPoints(pointsNeeded)) {
    return nullptr;
  }
  auto [inserted, ok] =
      cache.emplace(key, BuildCompoundPath(std::span<const Path>(scopePaths.data(), pathCount)));
  (void)ok;
  return &inserted->second;
}

bool IsVisibleFill(bool hidden, const Property<double>& opacityPercent, double frame) {
  return !hidden && std::clamp(EvaluateScalar(opacityPercent, frame) / 100.0, 0.0, 1.0) > 0.0;
}

bool IsVisibleStroke(bool hidden, const Property<double>& widthProp,
                     const Property<double>& opacityPercent, double frame) {
  const double width = EvaluateScalar(widthProp, frame);
  return !hidden && width > 0.0 && std::isfinite(width) &&
         std::clamp(EvaluateScalar(opacityPercent, frame) / 100.0, 0.0, 1.0) > 0.0;
}

bool IsVisiblePaintEntry(const RenderEntry& entry, const ShapeItem& item, double frame) {
  switch (entry.kind) {
    case RenderEntry::Kind::Fill: {
      const ShapeFill& fill = std::get<ShapeFill>(item);
      return IsVisibleFill(fill.hidden, fill.opacityPercent, frame);
    }
    case RenderEntry::Kind::GradientFill: {
      const ShapeGradientFill& fill = std::get<ShapeGradientFill>(item);
      return IsVisibleFill(fill.hidden, fill.opacityPercent, frame);
    }
    case RenderEntry::Kind::Stroke: {
      const ShapeStroke& stroke = std::get<ShapeStroke>(item);
      return IsVisibleStroke(stroke.hidden, stroke.width, stroke.opacityPercent, frame);
    }
    case RenderEntry::Kind::GradientStroke: {
      const ShapeGradientStroke& stroke = std::get<ShapeGradientStroke>(item);
      return IsVisibleStroke(stroke.hidden, stroke.width, stroke.opacityPercent, frame);
    }
    case RenderEntry::Kind::Group:
    case RenderEntry::Kind::Repeater: return false;
  }
  return false;
}

void EmitPaintEntry(RenderContext& ctx, const RenderEntry& entry, const ShapeItem& item,
                    const Path& compound, double scopeOpacity, double frame) {
  if (scopeOpacity < 1.0) {
    ctx.renderer.pushIsolatedLayer(scopeOpacity, svg::MixBlendMode::Normal);
  }
  switch (entry.kind) {
    case RenderEntry::Kind::Fill: DrawFill(ctx, compound, std::get<ShapeFill>(item), frame); break;
    case RenderEntry::Kind::Stroke:
      DrawStroke(ctx, compound, std::get<ShapeStroke>(item), frame);
      break;
    case RenderEntry::Kind::GradientFill:
      DrawGradientFill(ctx, compound, std::get<ShapeGradientFill>(item), frame);
      break;
    case RenderEntry::Kind::GradientStroke:
      DrawGradientStroke(ctx, compound, std::get<ShapeGradientStroke>(item), frame);
      break;
    case RenderEntry::Kind::Group:
    case RenderEntry::Kind::Repeater: break;
  }
  if (scopeOpacity < 1.0) {
    ctx.renderer.popIsolatedLayer();
  }
}

void EmitScopesForEntry(RenderContext& ctx, const RenderEntry& entry, const ShapeItem& item,
                        const std::vector<CollectedScope>& scopes, double frame,
                        std::unordered_map<std::uint64_t, Path>& compoundCache) {
  for (std::size_t s = entry.scopeCount; s-- > 0 && !ctx.limitHit;) {
    const CollectedScope& scope = scopes[s];
    const auto endIt =
        std::lower_bound(scope.itemIndices.begin(), scope.itemIndices.end(), entry.itemIndex);
    const std::size_t count = static_cast<std::size_t>(endIt - scope.itemIndices.begin());
    const Path* compound = GetOrBuildCompound(ctx, scope.paths, s, count, compoundCache);
    if (compound != nullptr) {
      EmitPaintEntry(ctx, entry, item, *compound, scope.opacity, frame);
    }
  }
}

bool HasSharedTrailingTrim(std::span<const TrailingTrim> trims) {
  for (const TrailingTrim& spec : trims) {
    if (spec.trim != nullptr && !spec.trim->hidden &&
        spec.trim->mode == LottieTrimMode::Individually) {
      return true;
    }
  }
  return false;
}

std::vector<TrailingTrim> CollectTrailingTrims(std::span<const ShapeItem> after,
                                               std::span<const TrailingTrim> outerTrims) {
  std::vector<TrailingTrim> trims;
  for (const ShapeItem& item : after) {
    if (const auto* trim = std::get_if<ShapeTrimPath>(&item); trim != nullptr && !trim->hidden) {
      trims.push_back(TrailingTrim{.trim = trim});
    }
  }
  trims.insert(trims.end(), outerTrims.begin(), outerTrims.end());
  return trims;
}

std::vector<double> ComputePrefixLengths(const ScopeCollector& collector, std::size_t itemCount,
                                         const Transform2d& measureFromLocal) {
  const bool isIdentity = measureFromLocal.isIdentity();
  std::vector<double> itemLengths(itemCount, 0.0);
  for (const CollectedScope& scope : collector.scopes) {
    for (std::size_t k = 0; k < scope.paths.size(); ++k) {
      if (scope.itemIndices[k] < itemCount) {
        itemLengths[scope.itemIndices[k]] +=
            isIdentity ? MeasurePathLength(scope.paths[k])
                       : MeasurePathLength(scope.paths[k].transformed(measureFromLocal));
      }
    }
  }
  std::vector<double> prefix(itemCount + 1u, 0.0);
  for (std::size_t i = 0; i < itemCount; ++i) {
    prefix[i + 1u] = prefix[i] + itemLengths[i];
  }
  return prefix;
}

void RecordTrimSnapshot(const ScopeCollector& collector, std::size_t itemCount,
                        std::size_t appliesAfterItem, const TrailingTrim& spec,
                        std::vector<TrimSnapshot>& snapshots) {
  if (spec.trim == nullptr || spec.trim->hidden) {
    return;
  }
  const bool useWindow = spec.hasGlobalWindow || spec.trim->mode == LottieTrimMode::Individually;
  TrimSnapshot snapshot{.trim = spec.trim, .appliesAfterItem = appliesAfterItem};
  if (useWindow) {
    snapshot.prefixLengths = ComputePrefixLengths(collector, itemCount, spec.measureFromLocal);
    snapshot.totalLength =
        spec.hasGlobalWindow ? spec.totalLength : snapshot.prefixLengths[itemCount];
    snapshot.outerPartOffset = spec.partOffset;
    snapshot.outerMeasureFromLocal = spec.measureFromLocal;
    snapshot.hasGlobalWindow = true;
  }
  snapshots.push_back(std::move(snapshot));
}

std::vector<TrailingTrim> TrimsFromSnapshots(std::span<const TrimSnapshot> snapshots,
                                             std::size_t targetIndex,
                                             const Transform2d& currentFromChild) {
  std::vector<TrailingTrim> trims;
  for (const TrimSnapshot& snap : snapshots) {
    if (snap.appliesAfterItem <= targetIndex) {
      continue;
    }
    if (snap.hasGlobalWindow) {
      const double partOffset =
          targetIndex < snap.prefixLengths.size() ? snap.prefixLengths[targetIndex] : 0.0;
      trims.push_back(TrailingTrim{
          .trim = snap.trim,
          .partOffset = snap.outerPartOffset + partOffset,
          .totalLength = snap.totalLength,
          .measureFromLocal = currentFromChild * snap.outerMeasureFromLocal,
          .hasGlobalWindow = true,
      });
    } else {
      trims.push_back(TrailingTrim{.trim = snap.trim});
    }
  }
  return trims;
}

void RenderWithRepeater(RenderContext& ctx, std::span<const ShapeItem> prefix,
                        const ShapeRepeater& rep, double frame,
                        std::span<const TrailingTrim> trailingTrims);

void EmitRenderEntries(RenderContext& ctx, std::span<const ShapeItem> items,
                       const std::vector<CollectedScope>& scopes,
                       const std::vector<RenderEntry>& entries,
                       std::span<const TrimSnapshot> snapshots,
                       std::span<const Transform2d> currentFromGroupTransforms, double frame) {
  std::unordered_map<std::uint64_t, Path> compoundCache;
  // SPEC: Lottie Animation Format (Shapes): items render back-to-front (index 0 is frontmost).
  for (auto it = entries.rbegin(); it != entries.rend() && !ctx.limitHit; ++it) {
    const ShapeItem& item = items[it->itemIndex];
    if (it->kind == RenderEntry::Kind::Group) {
      const Transform2d currentFromChild = it->itemIndex < currentFromGroupTransforms.size()
                                               ? currentFromGroupTransforms[it->itemIndex]
                                               : Transform2d();
      const std::vector<TrailingTrim> trims =
          TrimsFromSnapshots(snapshots, it->itemIndex, currentFromChild);
      RenderShapeGroup(ctx, *std::get<std::unique_ptr<ShapeGroup>>(item), frame, trims);
      continue;
    }
    if (it->kind == RenderEntry::Kind::Repeater) {
      const std::vector<TrailingTrim> trims =
          TrimsFromSnapshots(snapshots, it->itemIndex, Transform2d());
      RenderWithRepeater(ctx, items.subspan(0, it->itemIndex), std::get<ShapeRepeater>(item), frame,
                         trims);
      continue;
    }
    if (!IsVisiblePaintEntry(*it, item, frame)) {
      continue;
    }
    EmitScopesForEntry(ctx, *it, item, scopes, frame, compoundCache);
  }
}

void ClearCollectorScopes(ScopeCollector& collector) {
  for (CollectedScope& scope : collector.scopes) {
    scope.paths.clear();
    scope.itemIndices.clear();
    scope.orderIndices.clear();
  }
}

void ApplySharedTrimAcrossScopes(RenderContext& ctx, ScopeCollector& collector, double startPct,
                                 double endPct, double offsetDeg, double partOffset = 0.0,
                                 double totalLength = 0.0,
                                 const Transform2d& measureFromLocal = Transform2d()) {
  std::vector<OrderedPath> ordered = FlattenCollectorInOrder(collector);
  std::vector<Path> allPaths;
  std::vector<std::size_t> allSlots;
  allPaths.reserve(ordered.size());
  allSlots.reserve(ordered.size());
  std::size_t inputPoints = 0;
  for (std::size_t slot = 0; slot < ordered.size(); ++slot) {
    const std::size_t pts = ordered[slot].path.points().size();
    if (pts > ctx.maxEmittedPathPoints - inputPoints) {
      ctx.limitHit = true;
      return;
    }
    inputPoints += pts;
    allSlots.push_back(slot);
    allPaths.push_back(std::move(ordered[slot].path));
  }
  if (allPaths.empty() || !ctx.consumePathPoints(inputPoints)) {
    return;
  }
  const std::size_t remainingBudget = ctx.maxEmittedPathPoints - ctx.emittedPathPoints;
  std::vector<IndexedTrimmedPath> trimmed =
      totalLength > 0.0
          ? TrimIndexedPathsInWindow(allPaths, allSlots, startPct, endPct, offsetDeg, partOffset,
                                     totalLength, remainingBudget, measureFromLocal)
          : TrimIndexedPaths(allPaths, allSlots, startPct, endPct, offsetDeg, true,
                             remainingBudget);
  for (IndexedTrimmedPath& entry : trimmed) {
    const OrderedPath& src = ordered[entry.itemIndex];
    CollectedScope& dst = collector.scopes[src.scopeIndex];
    dst.paths.push_back(std::move(entry.path));
    dst.itemIndices.push_back(src.itemIndex);
    dst.orderIndices.push_back(src.orderIndex);
  }
}

void ApplyTrimToScope(RenderContext& ctx, CollectedScope& scope, double startPct, double endPct,
                      double offsetDeg) {
  if (scope.paths.empty() || ctx.limitHit) {
    return;
  }
  std::size_t inputPoints = 0;
  for (const Path& p : scope.paths) {
    const std::size_t pts = p.points().size();
    if (pts > ctx.maxEmittedPathPoints - inputPoints) {
      ctx.limitHit = true;
      scope.paths.clear();
      scope.itemIndices.clear();
      scope.orderIndices.clear();
      return;
    }
    inputPoints += pts;
  }
  if (!ctx.consumePathPoints(inputPoints)) {
    scope.paths.clear();
    scope.itemIndices.clear();
    scope.orderIndices.clear();
    return;
  }
  const std::size_t remainingBudget = ctx.maxEmittedPathPoints - ctx.emittedPathPoints;
  std::vector<std::size_t> slots(scope.paths.size());
  for (std::size_t i = 0; i < slots.size(); ++i) {
    slots[i] = i;
  }
  const std::vector<std::size_t> oldItems = std::move(scope.itemIndices);
  const std::vector<std::size_t> oldOrders = std::move(scope.orderIndices);
  std::vector<IndexedTrimmedPath> trimmed =
      TrimIndexedPaths(scope.paths, slots, startPct, endPct, offsetDeg, false, remainingBudget);
  scope.paths.clear();
  scope.itemIndices.clear();
  scope.orderIndices.clear();
  scope.paths.reserve(trimmed.size());
  scope.itemIndices.reserve(trimmed.size());
  scope.orderIndices.reserve(trimmed.size());
  for (IndexedTrimmedPath& entry : trimmed) {
    scope.paths.push_back(std::move(entry.path));
    scope.itemIndices.push_back(oldItems[entry.itemIndex]);
    scope.orderIndices.push_back(oldOrders[entry.itemIndex]);
  }
}

void ApplyTrimToCollector(RenderContext& ctx, const ShapeTrimPath& trim, double frame,
                          ScopeCollector& collector) {
  if (trim.hidden || collector.scopes.empty() || ctx.limitHit) {
    return;
  }
  const double startPct = EvaluateScalar(trim.startPercent, frame);
  const double endPct = EvaluateScalar(trim.endPercent, frame);
  const double offsetDeg = EvaluateScalar(trim.offsetDeg, frame);
  if (trim.mode == LottieTrimMode::Individually) {
    ApplySharedTrimAcrossScopes(ctx, collector, startPct, endPct, offsetDeg);
    return;
  }
  for (CollectedScope& scope : collector.scopes) {
    ApplyTrimToScope(ctx, scope, startPct, endPct, offsetDeg);
  }
}

void ApplyTrimSpec(RenderContext& ctx, const TrailingTrim& spec, double frame,
                   ScopeCollector& collector) {
  if (spec.trim == nullptr || spec.trim->hidden || collector.scopes.empty() || ctx.limitHit) {
    return;
  }
  if (!spec.hasGlobalWindow) {
    ApplyTrimToCollector(ctx, *spec.trim, frame, collector);
    return;
  }
  ApplySharedTrimAcrossScopes(ctx, collector, EvaluateScalar(spec.trim->startPercent, frame),
                              EvaluateScalar(spec.trim->endPercent, frame),
                              EvaluateScalar(spec.trim->offsetDeg, frame), spec.partOffset,
                              spec.totalLength, spec.measureFromLocal);
}

void RenderRepeaterCopy(RenderContext& ctx, std::span<const ShapeItem> prefix, double frame,
                        const Transform2d& parentFromCopy, double opacity,
                        std::span<const TrailingTrim> trailingTrims) {
  if (opacity <= 0.0 || ctx.limitHit) {
    return;
  }
  ctx.renderer.pushTransform(parentFromCopy);
  if (opacity < 1.0) {
    ctx.renderer.pushIsolatedLayer(opacity, svg::MixBlendMode::Normal);
  }
  RenderShapeItems(ctx, prefix, frame, trailingTrims);
  if (opacity < 1.0) {
    ctx.renderer.popIsolatedLayer();
  }
  ctx.renderer.popTransform();
}

std::vector<Transform2d> BuildRepeaterMatrices(const TransformProps& transform, double frame,
                                               std::size_t copyCount, double offset) {
  const double safeOffset = std::isfinite(offset) ? offset : 0.0;
  std::vector<Transform2d> parentFromCopyTransforms(copyCount);
  for (std::size_t i = 0; i < copyCount; ++i) {
    parentFromCopyTransforms[i] =
        EvaluateRepeaterCopyTransform(transform, frame, safeOffset, static_cast<double>(i));
  }
  return parentFromCopyTransforms;
}

bool PrefixHasPaintOrGroup(std::span<const ShapeItem> prefix) {
  for (const ShapeItem& item : prefix) {
    if (std::holds_alternative<ShapeFill>(item) || std::holds_alternative<ShapeStroke>(item) ||
        std::holds_alternative<ShapeGradientFill>(item) ||
        std::holds_alternative<ShapeGradientStroke>(item) ||
        std::holds_alternative<std::unique_ptr<ShapeGroup>>(item)) {
      return true;
    }
  }
  return false;
}

void AppendRepeatedScopeCopies(RenderContext& ctx, const std::vector<CollectedScope>& baseScopes,
                               const Transform2d& parentFromCopy, double copyOpacity,
                               ScopeCollector& outCollector) {
  if (copyOpacity <= 0.0) {
    return;
  }
  ScopeCollector temp;
  temp.scopes = baseScopes;
  std::unordered_map<std::size_t, std::size_t> copyScopeIds;
  for (OrderedPath& entry : FlattenCollectorInOrder(temp)) {
    const double scopeOpacity = baseScopes[entry.scopeIndex].opacity * copyOpacity;
    std::size_t copyScopeId = 0u;
    if (scopeOpacity < 1.0) {
      auto [it, inserted] = copyScopeIds.emplace(entry.scopeIndex, 0u);
      if (inserted) {
        it->second = ++outCollector.nextScopeId;
      }
      copyScopeId = it->second;
    }
    AppendCollectedPath(ctx, std::move(entry.path), parentFromCopy, scopeOpacity, copyScopeId,
                        outCollector);
  }
}

double RepeaterCopyOpacity(double startOp, double endOp, std::size_t stepIdx,
                           std::size_t copyCount) {
  // SPEC: Opacity runs from endOp (first-drawn/bottom) to startOp (last-drawn/top) in both modes.
  const std::size_t opacityIdx = copyCount - 1u - stepIdx;
  const double t = copyCount > 1u ? static_cast<double>(opacityIdx) / (copyCount - 1u) : 0.0;
  return startOp + (endOp - startOp) * t;
}

void CollectRepeatedPrefixGeometry(RenderContext& ctx,
                                   const std::vector<CollectedScope>& baseScopes,
                                   const ShapeRepeater& rep, double frame,
                                   ScopeCollector& outCollector) {
  const double rawCopies = EvaluateScalar(rep.copies, frame);
  if (!std::isfinite(rawCopies) || rawCopies <= 0.0) {
    return;
  }
  const std::size_t copyCount = std::min(
      static_cast<std::size_t>(std::ceil(std::min(rawCopies, 1e6))), ctx.data.maxRepeaterCopies);
  const std::vector<Transform2d> parentFromCopyTransforms =
      BuildRepeaterMatrices(rep.transform, frame, copyCount, EvaluateScalar(rep.offset, frame));
  const double startOp =
      std::clamp(EvaluateScalar(rep.startOpacityPercent, frame) / 100.0, 0.0, 1.0);
  const double endOp = std::clamp(EvaluateScalar(rep.endOpacityPercent, frame) / 100.0, 0.0, 1.0);
  for (std::size_t stepIdx = 0; stepIdx < copyCount && !ctx.limitHit; ++stepIdx) {
    if (ctx.repeaterIterations >= ctx.maxRepeaterIterations) {
      ctx.limitHit = true;
      break;
    }
    ++ctx.repeaterIterations;
    const std::size_t copyIdx =
        rep.order == LottieRepeaterOrder::Below ? (copyCount - 1u - stepIdx) : stepIdx;
    AppendRepeatedScopeCopies(ctx, baseScopes, parentFromCopyTransforms[copyIdx],
                              RepeaterCopyOpacity(startOp, endOp, stepIdx, copyCount),
                              outCollector);
  }
}

struct TrimRangeFractions {
  double start = 0.0;
  double end = 0.0;
  double span = 0.0;
  bool empty = true;
  bool full = false;
  bool wraps = false;
};

TrimRangeFractions NormalizeTrimFractions(double startPct, double endPct, double offsetDeg) {
  if (!std::isfinite(startPct) || !std::isfinite(endPct) || !std::isfinite(offsetDeg)) {
    return {};
  }
  double s = std::clamp(startPct, 0.0, 100.0) / 100.0;
  double e = std::clamp(endPct, 0.0, 100.0) / 100.0;
  if (s > e) {
    std::swap(s, e);
  }
  const double span = e - s;
  if (span <= 1e-6) {
    return {};
  }
  if (span >= 1.0 - 1e-6) {
    return {.start = 0.0, .end = 1.0, .span = 1.0, .empty = false, .full = true, .wraps = false};
  }
  double offset = std::fmod(offsetDeg / 360.0, 1.0);
  if (offset < 0.0) {
    offset += 1.0;
  }
  const double shiftedStart = std::fmod(s + offset, 1.0);
  const double shiftedEnd = shiftedStart + span;
  if (shiftedEnd > 1.0) {
    return {.start = shiftedStart,
            .end = shiftedEnd - 1.0,
            .span = span,
            .empty = false,
            .full = false,
            .wraps = true};
  }
  return {.start = shiftedStart,
          .end = shiftedEnd,
          .span = span,
          .empty = false,
          .full = false,
          .wraps = false};
}

struct RepeaterTrimState {
  LottieRepeaterOrder order = LottieRepeaterOrder::Below;
  std::vector<std::vector<Path>> copyPaths;
  std::vector<Transform2d> parentFromStep;
  std::vector<bool> active;
  std::vector<std::vector<TrailingTrim>> perCopy;
};

double MeasurePathsLength(RenderContext& ctx, std::span<const Path> paths,
                          const Transform2d& measureFromLocal) {
  const bool isIdentity = measureFromLocal.isIdentity();
  double scaledLen = 0.0;
  for (const Path& path : paths) {
    if (!ctx.consumeCollectedPoints(path.points().size())) {
      return 0.0;
    }
    scaledLen += isIdentity ? MeasurePathLength(path)
                            : MeasurePathLength(path.transformed(measureFromLocal));
  }
  return scaledLen;
}

void TrimPathsForStep(RenderContext& ctx, std::vector<Path>& paths, const TrimRangeFractions& range,
                      double startPct, double endPct, double offsetDeg, double partOffset,
                      double total, const Transform2d& measureFromCopy, bool useWindow) {
  if (range.empty || paths.empty() || (useWindow && total <= 1e-9)) {
    paths.clear();
    return;
  }
  if (range.full) {
    return;
  }
  std::vector<std::size_t> slots(paths.size());
  for (std::size_t i = 0; i < paths.size(); ++i) {
    slots[i] = i;
  }
  const std::size_t remainingBudget = ctx.maxEmittedPathPoints > ctx.collectedPathPoints
                                          ? (ctx.maxEmittedPathPoints - ctx.collectedPathPoints)
                                          : 0u;
  std::vector<IndexedTrimmedPath> trimmed =
      useWindow
          ? TrimIndexedPathsInWindow(paths, slots, startPct, endPct, offsetDeg, partOffset, total,
                                     remainingBudget, measureFromCopy)
          : TrimIndexedPaths(paths, slots, startPct, endPct, offsetDeg, false, remainingBudget);
  paths.clear();
  for (IndexedTrimmedPath& entry : trimmed) {
    if (!ctx.consumeCollectedPoints(entry.path.points().size())) {
      paths.clear();
      return;
    }
    paths.push_back(std::move(entry.path));
  }
}

RepeaterTrimState InitRepeaterTrimState(RenderContext& ctx, std::span<const ShapeItem> prefix,
                                        const ShapeRepeater& rep,
                                        const std::vector<Transform2d>& parentFromCopyTransforms,
                                        double startOp, double endOp, double frame) {
  const std::size_t copyCount = parentFromCopyTransforms.size();
  RepeaterTrimState state;
  state.order = rep.order;
  state.copyPaths.resize(copyCount);
  state.parentFromStep.resize(copyCount);
  state.active.assign(copyCount, false);
  state.perCopy.resize(copyCount);
  ScopeCollector baseCollector;
  CollectShapeItemsInto(ctx, prefix, frame, baseCollector);
  if (ctx.limitHit) {
    return state;
  }
  std::vector<Path> basePaths;
  std::size_t basePoints = 0u;
  for (OrderedPath& entry : FlattenCollectorInOrder(baseCollector)) {
    basePoints += entry.path.points().size();
    basePaths.push_back(std::move(entry.path));
  }
  for (std::size_t stepIdx = 0; stepIdx < copyCount && !ctx.limitHit; ++stepIdx) {
    if (ctx.repeaterIterations >= ctx.maxRepeaterIterations) {
      ctx.limitHit = true;
      break;
    }
    const std::size_t copyIdx =
        rep.order == LottieRepeaterOrder::Below ? (copyCount - 1u - stepIdx) : stepIdx;
    if (RepeaterCopyOpacity(startOp, endOp, stepIdx, copyCount) <= 0.0) {
      continue;
    }
    ++ctx.repeaterIterations;
    if (!ctx.consumeCollectedPoints(basePoints)) {
      return state;
    }
    state.copyPaths[stepIdx] = basePaths;
    state.parentFromStep[stepIdx] = parentFromCopyTransforms[copyIdx];
    state.active[stepIdx] = true;
  }
  return state;
}

void ApplyUniformRepeaterTrimStep(RenderContext& ctx, const TrailingTrim& spec,
                                  const TrimRangeFractions& range, double startPct, double endPct,
                                  double offsetDeg, bool hasNext, RepeaterTrimState& state) {
  for (std::size_t i = 0; i < state.copyPaths.size() && !ctx.limitHit; ++i) {
    if (!state.active[i]) {
      continue;
    }
    state.perCopy[i].push_back(TrailingTrim{.trim = spec.trim});
    if (hasNext) {
      TrimPathsForStep(ctx, state.copyPaths[i], range, startPct, endPct, offsetDeg, 0.0, 0.0,
                       Transform2d(), false);
    }
  }
}

std::vector<double> ComputeCopyStepLengths(RenderContext& ctx, const RepeaterTrimState& state,
                                           const Transform2d& specMeasureFromLocal,
                                           std::vector<Transform2d>& measureFromCopies) {
  const std::size_t copyCount = state.copyPaths.size();
  measureFromCopies.resize(copyCount);
  std::vector<double> copyLengths(copyCount, 0.0);
  for (std::size_t i = 0; i < copyCount && !ctx.limitHit; ++i) {
    if (!state.active[i]) {
      continue;
    }
    measureFromCopies[i] = state.parentFromStep[i] * specMeasureFromLocal;
    copyLengths[i] = MeasurePathsLength(ctx, state.copyPaths[i], measureFromCopies[i]);
  }
  return copyLengths;
}

void ApplyWindowedRepeaterTrimStep(RenderContext& ctx, const TrailingTrim& spec,
                                   const TrimRangeFractions& range, double startPct, double endPct,
                                   double offsetDeg, bool hasNext, RepeaterTrimState& state) {
  const std::size_t copyCount = state.copyPaths.size();
  std::vector<Transform2d> measureFromCopies;
  const std::vector<double> copyLengths =
      ComputeCopyStepLengths(ctx, state, spec.measureFromLocal, measureFromCopies);
  if (ctx.limitHit) {
    return;
  }
  const auto stepForCopy = [copyCount, order = state.order](std::size_t copyIdx) {
    return order == LottieRepeaterOrder::Below ? (copyCount - 1u - copyIdx) : copyIdx;
  };
  // SPEC: Lottie `m: 2` shared trim allocates arc length in logical copy order (0..N-1),
  // independent of back-to-front `Below` composite draw order.
  std::vector<double> prefix(copyCount + 1u, 0.0);
  for (std::size_t copyIdx = 0; copyIdx < copyCount; ++copyIdx) {
    prefix[copyIdx + 1u] = prefix[copyIdx] + copyLengths[stepForCopy(copyIdx)];
  }
  const double total = spec.hasGlobalWindow ? spec.totalLength : prefix[copyCount];
  const double base = spec.hasGlobalWindow ? spec.partOffset : 0.0;
  for (std::size_t copyIdx = 0; copyIdx < copyCount && !ctx.limitHit; ++copyIdx) {
    const std::size_t stepIdx = stepForCopy(copyIdx);
    if (!state.active[stepIdx]) {
      continue;
    }
    state.perCopy[stepIdx].push_back(TrailingTrim{
        .trim = spec.trim,
        .partOffset = base + prefix[copyIdx],
        .totalLength = total,
        .measureFromLocal = measureFromCopies[stepIdx],
        .hasGlobalWindow = true,
    });
    if (hasNext) {
      TrimPathsForStep(ctx, state.copyPaths[stepIdx], range, startPct, endPct, offsetDeg,
                       base + prefix[copyIdx], total, measureFromCopies[stepIdx], true);
    }
  }
}

std::vector<std::vector<TrailingTrim>> BuildRepeaterCopyTrims(
    RenderContext& ctx, std::span<const ShapeItem> prefix, const ShapeRepeater& rep,
    const std::vector<Transform2d>& parentFromCopyTransforms, double startOp, double endOp,
    std::span<const TrailingTrim> trailingTrims, double frame) {
  RepeaterTrimState state =
      InitRepeaterTrimState(ctx, prefix, rep, parentFromCopyTransforms, startOp, endOp, frame);
  std::vector<const TrailingTrim*> activeSpecs;
  for (const TrailingTrim& spec : trailingTrims) {
    if (spec.trim != nullptr && !spec.trim->hidden) {
      activeSpecs.push_back(&spec);
    }
  }
  for (std::size_t k = 0; k < activeSpecs.size() && !ctx.limitHit; ++k) {
    const TrailingTrim& spec = *activeSpecs[k];
    const double startPct = EvaluateScalar(spec.trim->startPercent, frame);
    const double endPct = EvaluateScalar(spec.trim->endPercent, frame);
    const double offsetDeg = EvaluateScalar(spec.trim->offsetDeg, frame);
    const TrimRangeFractions range = NormalizeTrimFractions(startPct, endPct, offsetDeg);
    const bool useWindow = spec.hasGlobalWindow || spec.trim->mode == LottieTrimMode::Individually;
    const bool hasNext = (k + 1u) < activeSpecs.size();
    if (useWindow) {
      ApplyWindowedRepeaterTrimStep(ctx, spec, range, startPct, endPct, offsetDeg, hasNext, state);
    } else {
      ApplyUniformRepeaterTrimStep(ctx, spec, range, startPct, endPct, offsetDeg, hasNext, state);
    }
  }
  return std::move(state.perCopy);
}

void RenderWithRepeater(RenderContext& ctx, std::span<const ShapeItem> prefix,
                        const ShapeRepeater& rep, double frame,
                        std::span<const TrailingTrim> trailingTrims) {
  if (!PrefixHasPaintOrGroup(prefix)) {
    return;
  }
  const double rawCopies = EvaluateScalar(rep.copies, frame);
  if (!std::isfinite(rawCopies) || rawCopies <= 0.0) {
    return;
  }
  const std::size_t copyCount = std::min(
      static_cast<std::size_t>(std::ceil(std::min(rawCopies, 1e6))), ctx.data.maxRepeaterCopies);
  const std::vector<Transform2d> parentFromCopyTransforms =
      BuildRepeaterMatrices(rep.transform, frame, copyCount, EvaluateScalar(rep.offset, frame));
  const double startOp =
      std::clamp(EvaluateScalar(rep.startOpacityPercent, frame) / 100.0, 0.0, 1.0);
  const double endOp = std::clamp(EvaluateScalar(rep.endOpacityPercent, frame) / 100.0, 0.0, 1.0);
  const bool needWindows = HasSharedTrailingTrim(trailingTrims);
  std::vector<std::vector<TrailingTrim>> copyTrims;
  if (needWindows) {
    copyTrims = BuildRepeaterCopyTrims(ctx, prefix, rep, parentFromCopyTransforms, startOp, endOp,
                                       trailingTrims, frame);
  }
  for (std::size_t stepIdx = 0; stepIdx < copyCount && !ctx.limitHit; ++stepIdx) {
    if (ctx.repeaterIterations >= ctx.maxRepeaterIterations) {
      ctx.limitHit = true;
      break;
    }
    ++ctx.repeaterIterations;
    const std::size_t copyIdx =
        rep.order == LottieRepeaterOrder::Below ? (copyCount - 1u - stepIdx) : stepIdx;
    const double copyOpacity = RepeaterCopyOpacity(startOp, endOp, stepIdx, copyCount);
    const std::span<const TrailingTrim> activeTrims =
        needWindows ? std::span<const TrailingTrim>(copyTrims[stepIdx]) : trailingTrims;
    RenderRepeaterCopy(ctx, prefix, frame, parentFromCopyTransforms[copyIdx], copyOpacity,
                       activeTrims);
  }
}

void RecordShapeEntry(const ShapeItem& item, std::size_t index, std::size_t scopeCount,
                      std::vector<RenderEntry>& entries) {
  if (std::holds_alternative<ShapeFill>(item)) {
    entries.push_back({RenderEntry::Kind::Fill, index, scopeCount});
  } else if (std::holds_alternative<ShapeStroke>(item)) {
    entries.push_back({RenderEntry::Kind::Stroke, index, scopeCount});
  } else if (std::holds_alternative<ShapeGradientFill>(item)) {
    entries.push_back({RenderEntry::Kind::GradientFill, index, scopeCount});
  } else if (std::holds_alternative<ShapeGradientStroke>(item)) {
    entries.push_back({RenderEntry::Kind::GradientStroke, index, scopeCount});
  } else if (const auto* groupPtr = std::get_if<std::unique_ptr<ShapeGroup>>(&item);
             groupPtr != nullptr && *groupPtr != nullptr) {
    entries.push_back({RenderEntry::Kind::Group, index, 0u});
  }
}

void ApplyTrailingTrims(RenderContext& ctx, std::span<const TrailingTrim> trailingTrims,
                        std::size_t itemCount, double frame, ScopeCollector& collector,
                        std::vector<TrimSnapshot>* snapshots) {
  for (const TrailingTrim& spec : trailingTrims) {
    if (snapshots != nullptr) {
      RecordTrimSnapshot(collector, itemCount, itemCount, spec, *snapshots);
    }
    ApplyTrimSpec(ctx, spec, frame, collector);
  }
}

void ApplyTrimItemInShapeLoop(RenderContext& ctx, const ShapeTrimPath& trim, std::size_t itemCount,
                              std::size_t itemIndex, double frame, bool hasGroupEntry,
                              ScopeCollector& collector, std::vector<TrimSnapshot>& snapshots) {
  if (hasGroupEntry) {
    RecordTrimSnapshot(collector, itemCount, itemIndex, TrailingTrim{.trim = &trim}, snapshots);
  }
  ApplyTrimToCollector(ctx, trim, frame, collector);
}

void RecordGroupIfPresent(RenderContext& ctx, const ShapeItem& item, std::size_t itemIndex,
                          double frame, ScopeCollector& collector, bool& hasDeferredEntry,
                          std::vector<Transform2d>& currentFromGroupTransforms) {
  if (const auto* groupPtr = std::get_if<std::unique_ptr<ShapeGroup>>(&item);
      groupPtr != nullptr && *groupPtr != nullptr) {
    hasDeferredEntry = true;
    currentFromGroupTransforms[itemIndex] = EvaluateTransform((*groupPtr)->transform, frame);
    CollectGroupGeometry(ctx, **groupPtr, frame, Transform2d(), 1.0, 0u, collector);
  }
}

void RenderShapeItems(RenderContext& ctx, std::span<const ShapeItem> items, double frame,
                      std::span<const TrailingTrim> trailingTrims) {
  // SPEC: Lottie Animation Format (Shapes): paints apply to preceding shapes including subgroups.
  ScopeCollector collector;
  std::vector<RenderEntry> entries;
  std::vector<TrimSnapshot> snapshots;
  std::vector<Transform2d> currentFromGroupTransforms(items.size());
  bool hasDeferredEntry = false;
  const Transform2d enclosingFromLocal;
  for (std::size_t i = 0; i < items.size() && !ctx.limitHit; ++i) {
    collector.currentItemIndex = i;
    const ShapeItem& item = items[i];
    if (TryCollectGeometry(ctx, item, frame, enclosingFromLocal, 1.0, 0u, collector)) {
      continue;
    }
    if (const auto* trim = std::get_if<ShapeTrimPath>(&item)) {
      ApplyTrimItemInShapeLoop(ctx, *trim, items.size(), i, frame, hasDeferredEntry, collector,
                               snapshots);
      continue;
    }
    if (const auto* rep = std::get_if<ShapeRepeater>(&item); rep != nullptr && !rep->hidden) {
      ScopeCollector repeated;
      repeated.currentItemIndex = i;
      if (i + 1u < items.size()) {
        CollectRepeatedPrefixGeometry(ctx, collector.scopes, *rep, frame, repeated);
      }
      entries.clear();
      snapshots.clear();
      hasDeferredEntry = false;
      if (PrefixHasPaintOrGroup(items.subspan(0, i))) {
        entries.push_back({RenderEntry::Kind::Repeater, i, 0u});
        hasDeferredEntry = true;
      }
      collector = std::move(repeated);
      continue;
    }
    RecordShapeEntry(item, i, collector.scopes.size(), entries);
    RecordGroupIfPresent(ctx, item, i, frame, collector, hasDeferredEntry,
                         currentFromGroupTransforms);
  }
  ApplyTrailingTrims(ctx, trailingTrims, items.size(), frame, collector,
                     hasDeferredEntry ? &snapshots : nullptr);
  EmitRenderEntries(ctx, items, collector.scopes, entries, snapshots, currentFromGroupTransforms,
                    frame);
}

Transform2d ComputeCompFromLayerTransform(const std::vector<Layer>& layers,
                                          const std::unordered_map<int, std::size_t>& indexToSlot,
                                          const Layer& layer, double frame) {
  Transform2d compFromLayer = EvaluateTransform(layer.transform, frame);
  std::optional<int> parentIndex = layer.parentIndex;
  for (std::size_t depth = 0; depth < layers.size() && parentIndex.has_value(); ++depth) {
    const auto it = indexToSlot.find(*parentIndex);
    if (it == indexToSlot.end()) {
      break;
    }
    const Layer& parent = layers[it->second];
    compFromLayer = compFromLayer * EvaluateTransform(parent.transform, frame);
    parentIndex = parent.parentIndex;
  }
  return IsFiniteTransform(compFromLayer) ? compFromLayer : Transform2d();
}

void DrawSolidWhiteRect(RenderContext& ctx, const Box2d& rect) {
  if (!ctx.consumeDrawCall()) {
    return;
  }
  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 255, 255, 255)));
  paint.stroke = svg::PaintServer::None{};
  ctx.renderer.setPaint(paint);
  ctx.renderer.drawRect(rect, svg::StrokeParams{});
}

void DrawMaskShape(RenderContext& ctx, const Path& maskPath, double opacity) {
  if (!ctx.consumeDrawCall()) {
    return;
  }
  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = svg::PaintServer::Solid(css::Color(ToRgba(Color4d{1.0, 1.0, 1.0, 1.0}, opacity)));
  paint.stroke = svg::PaintServer::None{};
  ctx.renderer.setPaint(paint);
  svg::PathShape shape{.path = &maskPath};
  ctx.renderer.drawPath(shape, svg::StrokeParams{});
}

void DrawOpacityWhiteRect(RenderContext& ctx, const Box2d& rect, double opacity) {
  if (!ctx.consumeDrawCall()) {
    return;
  }
  svg::PaintParams paint;
  paint.viewBox = rect;
  paint.fill = svg::PaintServer::Solid(css::Color(ToRgba(Color4d{1.0, 1.0, 1.0, 1.0}, opacity)));
  paint.stroke = svg::PaintServer::None{};
  ctx.renderer.setPaint(paint);
  ctx.renderer.drawRect(rect, svg::StrokeParams{});
}

svg::MaskComposite ResolveMaskComposite(const LottieMask& mask, bool firstMask) {
  if (firstMask) {
    return svg::MaskComposite::Add;
  }
  if (mask.mode == LottieMaskMode::Intersect) {
    return svg::MaskComposite::Intersect;
  }
  if (mask.mode == LottieMaskMode::Difference) {
    return svg::MaskComposite::Exclude;
  }
  return svg::MaskComposite::Add;
}

void DrawInvertedMaskCoverage(RenderContext& ctx, const Path& path, double opacity) {
  // INVARIANT: Complement the opaque contour before applying opacity so the result is
  // `opacity * (1 - coverage)` rather than `1 - opacity * coverage`.
  DrawMaskShape(ctx, path, 1.0);
  ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Subtract);
  DrawSolidWhiteRect(ctx, ctx.compBounds);
  ctx.renderer.popMaskCompositeLayer();
  if (opacity < 1.0) {
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Intersect);
    DrawOpacityWhiteRect(ctx, ctx.compBounds, opacity);
    ctx.renderer.popMaskCompositeLayer();
  }
}

void RenderEmptyMaskEntry(RenderContext& ctx, const LottieMask& mask, double opacity,
                          bool& firstMask) {
  if (mask.inverted && opacity > 0.0) {
    ctx.renderer.pushMaskCompositeLayer(ResolveMaskComposite(mask, firstMask));
    DrawOpacityWhiteRect(ctx, ctx.compBounds, opacity);
    ctx.renderer.popMaskCompositeLayer();
  } else if (!firstMask && mask.mode == LottieMaskMode::Intersect) {
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Intersect);
    ctx.renderer.popMaskCompositeLayer();
  }
  // INVARIANT: Record that the first mask was processed so later Intersect masks stay Intersect.
  firstMask = false;
}

void RenderMaskLayerEntry(RenderContext& ctx, const LottieMask& mask,
                          const Transform2d& compFromLayer, double frame, bool& firstMask) {
  const double opacity = std::clamp(EvaluateScalar(mask.opacityPercent, frame) / 100.0, 0.0, 1.0);
  const Path path =
      BuildBezierPathFromShape(EvaluateBezier(mask.path, frame), ctx.data.maxVerticesPerShape)
          .transformed(compFromLayer);
  if (path.empty() || opacity <= 0.0) {
    RenderEmptyMaskEntry(ctx, mask, opacity, firstMask);
    return;
  }
  ctx.renderer.pushMaskCompositeLayer(ResolveMaskComposite(mask, firstMask));
  if (mask.inverted) {
    DrawInvertedMaskCoverage(ctx, path, opacity);
  } else {
    DrawMaskShape(ctx, path, opacity);
  }
  ctx.renderer.popMaskCompositeLayer();
  firstMask = false;
}

bool IsSubtractMask(const LottieMask& mask) {
  return mask.mode == LottieMaskMode::Subtract;
}

std::vector<const LottieMask*> CollectActiveMasks(const std::vector<LottieMask>& masks) {
  std::vector<const LottieMask*> active;
  for (const LottieMask& mask : masks) {
    if (mask.mode != LottieMaskMode::None) {
      active.push_back(&mask);
    }
  }
  return active;
}

void PushSubtractMask(RenderContext& ctx, const LottieMask& sub, const Transform2d& compFromLayer,
                      double frame) {
  const double opacity = std::clamp(EvaluateScalar(sub.opacityPercent, frame) / 100.0, 0.0, 1.0);
  const Path path =
      BuildBezierPathFromShape(EvaluateBezier(sub.path, frame), ctx.data.maxVerticesPerShape)
          .transformed(compFromLayer);
  ctx.renderer.pushMask(ctx.compBounds, svg::MaskType::Alpha);
  if (opacity <= 0.0 || (!sub.inverted && path.empty())) {
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Add);
    DrawSolidWhiteRect(ctx, ctx.compBounds);
    ctx.renderer.popMaskCompositeLayer();
  } else if (sub.inverted && path.empty()) {
    if (opacity < 1.0) {
      ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Add);
      DrawOpacityWhiteRect(ctx, ctx.compBounds, 1.0 - opacity);
      ctx.renderer.popMaskCompositeLayer();
    }
  } else {
    // INVARIANT: MaskComposite::Subtract computes `upper * (1 - lower)`, yielding `1 - M`.
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Add);
    if (sub.inverted) {
      DrawInvertedMaskCoverage(ctx, path, opacity);
    } else {
      DrawMaskShape(ctx, path, opacity);
    }
    ctx.renderer.popMaskCompositeLayer();
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Subtract);
    DrawSolidWhiteRect(ctx, ctx.compBounds);
    ctx.renderer.popMaskCompositeLayer();
  }
  ctx.renderer.transitionMaskToContent();
}

void ApplyMaskChain(RenderContext& ctx, std::span<const LottieMask* const> active,
                    const Transform2d& compFromLayer, double frame,
                    const std::function<void()>& drawContent) {
  if (active.empty()) {
    drawContent();
    return;
  }
  const LottieMask* last = active.back();
  if (IsSubtractMask(*last)) {
    PushSubtractMask(ctx, *last, compFromLayer, frame);
    ApplyMaskChain(ctx, active.subspan(0, active.size() - 1u), compFromLayer, frame, drawContent);
    ctx.renderer.popMask();
    return;
  }
  std::size_t runStart = active.size();
  while (runStart > 0 && !IsSubtractMask(*active[runStart - 1u])) {
    --runStart;
  }
  ctx.renderer.pushMask(ctx.compBounds, svg::MaskType::Alpha);
  bool firstMask = true;
  if (runStart > 0) {
    // INVARIANT: Preserve exact Lottie mask evaluation order (e.g. (A - B) + C) by nesting the
    // preceding prefix inside an Add composite layer before applying the trailing positive run.
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Add);
    ApplyMaskChain(ctx, active.subspan(0, runStart), compFromLayer, frame,
                   [&]() { DrawSolidWhiteRect(ctx, ctx.compBounds); });
    ctx.renderer.popMaskCompositeLayer();
    firstMask = false;
  }
  for (std::size_t i = runStart; i < active.size(); ++i) {
    RenderMaskLayerEntry(ctx, *active[i], compFromLayer, frame, firstMask);
  }
  ctx.renderer.transitionMaskToContent();
  drawContent();
  ctx.renderer.popMask();
}

void WithLayerMasks(RenderContext& ctx, const Layer& layer, const Transform2d& compFromLayer,
                    double frame, const std::function<void()>& drawContent) {
  const std::vector<const LottieMask*> active = CollectActiveMasks(layer.masks);
  ApplyMaskChain(ctx, active, compFromLayer, frame, drawContent);
}

void RenderLayerList(RenderContext& ctx, const std::vector<Layer>& layers,
                     const std::unordered_map<int, std::size_t>& indexToSlot, double frame);

void RenderSolidLayer(RenderContext& ctx, const Layer& layer) {
  if (layer.solidWidth <= 0.0 || layer.solidHeight <= 0.0 || !ctx.consumeDrawCall()) {
    return;
  }
  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = svg::PaintServer::Solid(css::Color(ToRgba(layer.solidColor, 1.0)));
  paint.stroke = svg::PaintServer::None{};
  ctx.renderer.setPaint(paint);
  ctx.renderer.drawRect(Box2d::WithSize(Vector2d(layer.solidWidth, layer.solidHeight)),
                        svg::StrokeParams{});
}

void RenderImageLayer(RenderContext& ctx, const Layer& layer) {
  const auto assetIt = ctx.data.assetIdToSlot.find(layer.refId);
  if (assetIt == ctx.data.assetIdToSlot.end()) {
    return;
  }
  const Asset& asset = ctx.data.assets[assetIt->second];
  if (!asset.image.has_value() || !ctx.consumeDrawCall()) {
    return;
  }
  const svg::ImageResource& image = *asset.image;
  const double drawW = asset.width > 0.0 ? asset.width : static_cast<double>(image.width);
  const double drawH = asset.height > 0.0 ? asset.height : static_cast<double>(image.height);
  svg::ImageParams params;
  params.targetRect = Box2d::WithSize(Vector2d(drawW, drawH));
  ctx.renderer.drawImage(image, params);
}

double ResolvePrecompChildFrame(const Layer& layer, double frame, double frameRate) {
  if (!layer.hasTimeRemap) {
    return (frame - layer.startTime) / layer.timeStretch;
  }
  const double childFrame = EvaluateScalar(layer.timeRemap, frame) * frameRate;
  // SPEC: Match lottie-web CompElement.js: step back one full frame at the precomp out-point.
  if (layer.outPoint > 0.0 && childFrame >= layer.outPoint && childFrame <= layer.outPoint + 1e-6) {
    return std::max(0.0, layer.outPoint - 1.0);
  }
  return childFrame;
}

void RenderPrecompLayer(RenderContext& ctx, const Layer& layer, double frame) {
  if (ctx.precompDepth >= ctx.data.maxPrecompDepth) {
    ctx.limitHit = true;
    return;
  }
  const auto assetIt = ctx.data.assetIdToSlot.find(layer.refId);
  if (assetIt == ctx.data.assetIdToSlot.end()) {
    return;
  }
  const Asset& asset = ctx.data.assets[assetIt->second];
  if (!asset.isPrecomp) {
    return;
  }
  const double clipW = layer.precompWidth > 0.0 ? layer.precompWidth : asset.width;
  const double clipH = layer.precompHeight > 0.0 ? layer.precompHeight : asset.height;
  const double childFrame = ResolvePrecompChildFrame(layer, frame, ctx.data.frameRate);
  ++ctx.precompDepth;
  const Box2d savedBounds = ctx.compBounds;
  if (clipW > 0.0 && clipH > 0.0) {
    const Box2d precompBounds = Box2d::WithSize(Vector2d(clipW, clipH));
    ctx.compBounds = precompBounds;
    svg::ResolvedClip clip;
    clip.clipRect = precompBounds;
    ctx.renderer.pushClip(clip);
    RenderLayerList(ctx, asset.layers, asset.layerIndexToSlot, childFrame);
    ctx.renderer.popClip();
    ctx.compBounds = savedBounds;
  } else {
    RenderLayerList(ctx, asset.layers, asset.layerIndexToSlot, childFrame);
  }
  --ctx.precompDepth;
}

void DispatchLayerContent(RenderContext& ctx, const Layer& layer, double frame) {
  switch (layer.type) {
    case LayerType::Solid: RenderSolidLayer(ctx, layer); break;
    case LayerType::Shape: RenderShapeItems(ctx, layer.shapes, frame); break;
    case LayerType::Precomp: RenderPrecompLayer(ctx, layer, frame); break;
    case LayerType::Image: RenderImageLayer(ctx, layer); break;
    default: break;
  }
}

bool IsRenderableLayer(LayerType type) {
  return type == LayerType::Solid || type == LayerType::Shape || type == LayerType::Precomp ||
         type == LayerType::Image;
}

void RenderLayerBody(RenderContext& ctx, const std::vector<Layer>& layers,
                     const std::unordered_map<int, std::size_t>& indexToSlot, const Layer& layer,
                     double frame, bool applyComposite = true) {
  const double opacity = EvaluateOpacity(layer.transform, frame);
  if (!IsRenderableLayer(layer.type) || opacity <= 0.0) {
    return;
  }
  const Transform2d compFromLayer =
      ComputeCompFromLayerTransform(layers, indexToSlot, layer, frame);
  const svg::MixBlendMode blend = ConvertBlendMode(layer.blendMode);
  const bool isolate = applyComposite && (opacity < 1.0 || blend != svg::MixBlendMode::Normal);
  // INVARIANT: Isolate blend/opacity outside mask capture so blending sees the backdrop.
  if (isolate) {
    ctx.renderer.pushIsolatedLayer(opacity, blend);
  }
  WithLayerMasks(ctx, layer, compFromLayer, frame, [&]() {
    ctx.renderer.pushTransform(compFromLayer);
    DispatchLayerContent(ctx, layer, frame);
    ctx.renderer.popTransform();
  });
  if (isolate) {
    ctx.renderer.popIsolatedLayer();
  }
}

std::optional<std::size_t> FindMatteSlot(const std::vector<Layer>& layers,
                                         const std::unordered_map<int, std::size_t>& indexToSlot,
                                         std::size_t layerSlot) {
  const Layer& layer = layers[layerSlot];
  if (layer.matteType == LottieMatteType::None) {
    return std::nullopt;
  }
  if (layer.matteTargetIndex.has_value()) {
    const auto it = indexToSlot.find(*layer.matteTargetIndex);
    return (it != indexToSlot.end() && it->second != layerSlot) ? std::optional(it->second)
                                                                : std::nullopt;
  }
  // SPEC: Without explicit `tp`, Lottie uses the immediately preceding layer regardless of `td`.
  return layerSlot > 0 ? std::optional(layerSlot - 1u) : std::nullopt;
}

bool IsImplicitMatteSource(const std::vector<Layer>& layers, std::size_t slot) {
  return slot + 1u < layers.size() && layers[slot + 1u].matteType != LottieMatteType::None &&
         !layers[slot + 1u].matteTargetIndex.has_value();
}

constexpr std::size_t kMaxMatteChainDepth = 64u;

void RenderLayerOrMatte(RenderContext& ctx, const std::vector<Layer>& layers,
                        const std::unordered_map<int, std::size_t>& indexToSlot,
                        std::size_t layerSlot, double frame,
                        std::vector<std::size_t>& visitingMattes);

void DrawInvertedLumaMatte(RenderContext& ctx, const std::vector<Layer>& layers,
                           const std::unordered_map<int, std::size_t>& indexToSlot,
                           std::size_t matteSlot, double frame,
                           std::vector<std::size_t>& visitingMattes) {
  if (!ctx.consumeDrawCall()) {
    return;
  }
  svg::PaintParams bgPaint;
  bgPaint.viewBox = ctx.compBounds;
  bgPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 0, 255)));
  bgPaint.stroke = svg::PaintServer::None{};
  ctx.renderer.setPaint(bgPaint);
  ctx.renderer.drawRect(ctx.compBounds, svg::StrokeParams{});
  // INVARIANT: Isolate the matte source so its blend mode cannot observe the synthetic black base.
  ctx.renderer.pushIsolatedLayer(1.0, svg::MixBlendMode::Normal);
  RenderLayerOrMatte(ctx, layers, indexToSlot, matteSlot, frame, visitingMattes);
  ctx.renderer.popIsolatedLayer();
  // INVARIANT: Difference against opaque white computes `1 - RGB` without optional SVG filters.
  ctx.renderer.pushIsolatedLayer(1.0, svg::MixBlendMode::Difference);
  DrawSolidWhiteRect(ctx, ctx.compBounds);
  ctx.renderer.popIsolatedLayer();
}

void RenderMatteSource(RenderContext& ctx, const std::vector<Layer>& layers,
                       const std::unordered_map<int, std::size_t>& indexToSlot, const Layer& layer,
                       std::size_t matteSlot, double frame,
                       std::vector<std::size_t>& visitingMattes) {
  if (layer.matteType == LottieMatteType::AlphaInverted) {
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Add);
    RenderLayerOrMatte(ctx, layers, indexToSlot, matteSlot, frame, visitingMattes);
    ctx.renderer.popMaskCompositeLayer();
    ctx.renderer.pushMaskCompositeLayer(svg::MaskComposite::Subtract);
    DrawSolidWhiteRect(ctx, ctx.compBounds);
    ctx.renderer.popMaskCompositeLayer();
  } else if (layer.matteType == LottieMatteType::LumaInverted) {
    DrawInvertedLumaMatte(ctx, layers, indexToSlot, matteSlot, frame, visitingMattes);
  } else {
    RenderLayerOrMatte(ctx, layers, indexToSlot, matteSlot, frame, visitingMattes);
  }
}

bool IsMatteLayerVisible(const Layer& matte, double frame) {
  return !matte.hidden && frame >= matte.inPoint && frame < matte.outPoint;
}

bool IsInvertedMatte(LottieMatteType matteType) {
  return matteType == LottieMatteType::AlphaInverted || matteType == LottieMatteType::LumaInverted;
}

svg::MaskType MatteMaskType(LottieMatteType matteType) {
  const bool isLuma =
      matteType == LottieMatteType::Luma || matteType == LottieMatteType::LumaInverted;
  return isLuma ? svg::MaskType::Luminance : svg::MaskType::Alpha;
}

void RenderLayerWithMatte(RenderContext& ctx, const std::vector<Layer>& layers,
                          const std::unordered_map<int, std::size_t>& indexToSlot,
                          std::size_t layerSlot, std::size_t matteSlot, double frame,
                          std::vector<std::size_t>& visitingMattes) {
  const Layer& layer = layers[layerSlot];
  const double opacity = EvaluateOpacity(layer.transform, frame);
  if (!IsRenderableLayer(layer.type) || opacity <= 0.0) {
    return;
  }
  const Layer& matte = layers[matteSlot];
  if (!IsMatteLayerVisible(matte, frame)) {
    if (IsInvertedMatte(layer.matteType)) {
      RenderLayerBody(ctx, layers, indexToSlot, layer, frame);
    }
    return;
  }
  const svg::MixBlendMode blend = ConvertBlendMode(layer.blendMode);
  const bool isolate = (opacity < 1.0 || blend != svg::MixBlendMode::Normal);
  if (isolate) {
    ctx.renderer.pushIsolatedLayer(opacity, blend);
  }
  ctx.renderer.pushMask(ctx.compBounds, MatteMaskType(layer.matteType));
  RenderMatteSource(ctx, layers, indexToSlot, layer, matteSlot, frame, visitingMattes);
  ctx.renderer.transitionMaskToContent();
  RenderLayerBody(ctx, layers, indexToSlot, layer, frame, /*applyComposite=*/false);
  ctx.renderer.popMask();
  if (isolate) {
    ctx.renderer.popIsolatedLayer();
  }
}

void RenderLayerOrMatte(RenderContext& ctx, const std::vector<Layer>& layers,
                        const std::unordered_map<int, std::size_t>& indexToSlot,
                        std::size_t layerSlot, double frame,
                        std::vector<std::size_t>& visitingMattes) {
  if (ctx.limitHit) {
    return;
  }
  if (visitingMattes.size() >= kMaxMatteChainDepth ||
      std::find(visitingMattes.begin(), visitingMattes.end(), layerSlot) != visitingMattes.end()) {
    ctx.limitHit = true;
    return;
  }
  if (ctx.layerVisits >= ctx.maxLayerVisits) {
    ctx.limitHit = true;
    return;
  }
  ++ctx.layerVisits;
  if (const std::optional<std::size_t> matteSlot = FindMatteSlot(layers, indexToSlot, layerSlot)) {
    visitingMattes.push_back(layerSlot);
    RenderLayerWithMatte(ctx, layers, indexToSlot, layerSlot, *matteSlot, frame, visitingMattes);
    visitingMattes.pop_back();
  } else {
    RenderLayerBody(ctx, layers, indexToSlot, layers[layerSlot], frame);
  }
}

void RenderLayerList(RenderContext& ctx, const std::vector<Layer>& layers,
                     const std::unordered_map<int, std::size_t>& indexToSlot, double frame) {
  std::vector<std::size_t> visitingMattes;
  // SPEC: Lottie Animation Format (Layers): layers draw back-to-front (index 0 is frontmost).
  for (std::size_t rev = 0; rev < layers.size() && !ctx.limitHit; ++rev) {
    const std::size_t slot = layers.size() - 1u - rev;
    const Layer& layer = layers[slot];
    if (layer.hidden || layer.isMatteSource || IsImplicitMatteSource(layers, slot) ||
        frame < layer.inPoint || frame >= layer.outPoint) {
      continue;
    }
    RenderLayerOrMatte(ctx, layers, indexToSlot, slot, frame, visitingMattes);
  }
}

}  // namespace

Player::Player(Animation animation) : animation_(std::move(animation)) {
  currentFrame_ = animation_.inPoint();
}

void Player::setTimeSeconds(double seconds) {
  if (!std::isfinite(seconds)) {
    return;
  }
  timeSeconds_ = std::max(0.0, seconds);
  currentFrame_ = frameAtTime(timeSeconds_);
}

void Player::setFrame(double frame) {
  if (!std::isfinite(frame)) {
    return;
  }
  const double ip = animation_.inPoint();
  const double op = animation_.outPoint();
  currentFrame_ = std::clamp(frame, ip, op);
  const double fr = animation_.frameRate();
  if (fr > 0.0 && speed_ > 0.0) {
    timeSeconds_ = (currentFrame_ - ip) / (fr * speed_);
  }
}

void Player::setSpeed(double speed) {
  if (std::isfinite(speed) && speed >= 0.0) {
    speed_ = speed;
    currentFrame_ = frameAtTime(timeSeconds_);
  }
}

bool IsValidPositiveRect(const Box2d& rect) {
  return std::isfinite(rect.width()) && std::isfinite(rect.height()) && rect.width() > 0.0 &&
         rect.height() > 0.0;
}

double EffectiveFrameRate(double frameRate, double speed) {
  const double effectiveFps = frameRate * speed;
  return (std::isfinite(effectiveFps) && effectiveFps > 0.0) ? effectiveFps : 0.0;
}

double AdvanceToNextFrameBoundary(double t, double effectiveFps) {
  double nextTime = (std::floor(t * effectiveFps) + 1.0) / effectiveFps;
  if (!std::isfinite(nextTime) || nextTime <= t) {
    return std::nextafter(t, std::numeric_limits<double>::infinity());
  }
  return nextTime;
}

double Player::frameAtTime(double seconds) const {
  const double ip = animation_.inPoint();
  const double op = animation_.outPoint();
  const double effectiveFps = EffectiveFrameRate(animation_.frameRate(), speed_);
  if (!std::isfinite(seconds) || seconds <= 0.0 || effectiveFps <= 0.0 || op <= ip) {
    return ip;
  }
  const double span = op - ip;
  if (seconds > std::numeric_limits<double>::max() / effectiveFps) {
    return loop_ ? ip : op;
  }
  const double elapsedFrames = seconds * effectiveFps;
  if (loop_) {
    const double wrapped = std::fmod(elapsedFrames, span);
    return ip + (wrapped < 0.0 ? wrapped + span : wrapped);
  }
  return ip + std::min(elapsedFrames, span);
}

bool Player::isFinishedAt(double seconds) const {
  if (loop_) {
    return false;
  }
  const double span = animation_.outPoint() - animation_.inPoint();
  const double fr = animation_.frameRate();
  if (span <= 0.0 || fr <= 0.0) {
    return true;
  }
  const double effectiveFps = EffectiveFrameRate(fr, speed_);
  if (!std::isfinite(seconds) || effectiveFps <= 0.0) {
    return false;
  }
  if (seconds > std::numeric_limits<double>::max() / effectiveFps) {
    return true;
  }
  return seconds * effectiveFps >= span;
}

std::optional<double> Player::nextFrameTime(double currentSeconds) const {
  const double span = animation_.outPoint() - animation_.inPoint();
  const double effectiveFps = EffectiveFrameRate(animation_.frameRate(), speed_);
  if (!std::isfinite(currentSeconds) || effectiveFps <= 0.0 || span <= 0.0 ||
      isFinishedAt(currentSeconds)) {
    return std::nullopt;
  }
  const double t = std::max(0.0, currentSeconds);
  if (t > std::numeric_limits<double>::max() / effectiveFps) {
    return std::nullopt;
  }
  double nextTime = AdvanceToNextFrameBoundary(t, effectiveFps);
  if (!loop_) {
    nextTime = std::min(nextTime, span / effectiveFps);
    if (nextTime <= t) {
      return std::nullopt;
    }
  }
  return nextTime;
}

bool Player::render(svg::RendererInterface& renderer, const Box2d& targetRect) const {
  return render(renderer, targetRect, svg::PreserveAspectRatio::Default());
}

bool Player::render(svg::RendererInterface& renderer, const Box2d& targetRect,
                    const svg::PreserveAspectRatio& preserveAspectRatio) const {
  if (!animation_.data_ || !IsValidPositiveRect(targetRect)) {
    return false;
  }
  const AnimationData& data = *animation_.data_;
  const Box2d compBounds = Box2d::WithSize(Vector2d(data.width, data.height));
  if (compBounds.isEmpty()) {
    return false;
  }
  RenderContext ctx{
      .renderer = renderer,
      .data = data,
      .compBounds = compBounds,
  };
  svg::ResolvedClip compClip;
  compClip.clipRect = targetRect;
  renderer.pushClip(compClip);
  renderer.pushTransform(
      preserveAspectRatio.elementContentFromViewBoxTransform(targetRect, compBounds));
  svg::ResolvedClip boundsClip;
  boundsClip.clipRect = compBounds;
  renderer.pushClip(boundsClip);

  // SPEC: Retain the final visible frame below the exclusive composition out-point when done.
  const double renderFrame = (currentFrame_ >= data.outPoint && data.outPoint > data.inPoint)
                                 ? std::nextafter(data.outPoint, data.inPoint)
                                 : currentFrame_;
  RenderLayerList(ctx, data.layers, data.layerIndexToSlot, renderFrame);
  renderer.popClip();
  renderer.popTransform();
  renderer.popClip();
  return !ctx.limitHit;
}

}  // namespace donner::lottie
