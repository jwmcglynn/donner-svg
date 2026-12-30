#include "donner/lottie/LottiePlayer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/css/Color.h"
#include "donner/lottie/LottieTypes.h"
#include "donner/svg/core/MixBlendMode.h"
#include "donner/svg/core/PreserveAspectRatio.h"
#include "donner/svg/core/Stroke.h"
#include "donner/svg/renderer/RendererInterface.h"

namespace donner::lottie {
namespace {

constexpr double kPi = 3.14159265358979323846;

double DegreesToRadians(double degrees) {
  return degrees * (kPi / 180.0);
}

bool IsFinitePoint(const Vector2d& pt) {
  return std::isfinite(pt.x) && std::isfinite(pt.y);
}

css::RGBA ToRgba(const Color4d& color, double opacityMultiplier) {
  const double clampedOpacity = std::clamp(opacityMultiplier, 0.0, 1.0);
  const auto channel = [](double v) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
  };
  return css::RGBA(channel(color.r), channel(color.g), channel(color.b),
                   channel(color.a * clampedOpacity));
}

bool IsFiniteTransform(const Transform2d& transform) {
  for (double entry : transform.data) {
    if (!std::isfinite(entry)) {
      return false;
    }
  }
  return true;
}

Transform2d BuildParentFromLocalTransform(const TransformProps& props) {
  const Vector2d anchor = props.anchor.initialValue();
  const Vector2d position =
      props.splitPosition ? Vector2d(props.positionX.initialValue(), props.positionY.initialValue())
                          : props.position.initialValue();
  const Vector2d scalePercent = props.scale.initialValue();
  const double rotationRad = DegreesToRadians(props.rotationDeg.initialValue());
  const double skewDeg = std::clamp(props.skewDeg.initialValue(), -89.0, 89.0);
  const double skewRad = DegreesToRadians(skewDeg);
  const double skewAxisRad = DegreesToRadians(props.skewAxisDeg.initialValue());

  Transform2d parentFromLocal = Transform2d::Translate(-anchor.x, -anchor.y) *
                                Transform2d::Scale(scalePercent.x / 100.0, scalePercent.y / 100.0);
  if (std::abs(skewRad) > 1e-9) {
    parentFromLocal = parentFromLocal * Transform2d::Rotate(-skewAxisRad) *
                      Transform2d::SkewX(-skewRad) * Transform2d::Rotate(skewAxisRad);
  }
  parentFromLocal = parentFromLocal * Transform2d::Rotate(rotationRad) *
                    Transform2d::Translate(position.x, position.y);
  return IsFiniteTransform(parentFromLocal) ? parentFromLocal : Transform2d();
}

double NormalizedOpacity(const TransformProps& props) {
  return std::clamp(props.opacityPercent.initialValue() / 100.0, 0.0, 1.0);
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

Path BuildRectPath(const ShapeRect& rect) {
  const std::optional<Box2d> box =
      BuildCenteredBox(rect.position.initialValue(), rect.size.initialValue());
  if (!box.has_value()) {
    return Path();
  }
  const double radius = std::max(0.0, rect.roundness.initialValue());
  PathBuilder builder;
  if (std::isfinite(radius) && radius > 0.0) {
    // SPEC: Lottie Animation Format (Shapes): rectangle roundness clamps to half the shorter side.
    const double clampedRadius = std::min({radius, box->width() * 0.5, box->height() * 0.5});
    builder.addRoundedRect(*box, clampedRadius, clampedRadius);
  } else {
    builder.addRect(*box);
  }
  return ApplyShapeDirection(builder.build(), rect.direction);
}

Path BuildEllipsePath(const ShapeEllipse& ellipse) {
  const std::optional<Box2d> box =
      BuildCenteredBox(ellipse.position.initialValue(), ellipse.size.initialValue());
  return box.has_value()
             ? ApplyShapeDirection(PathBuilder().addEllipse(*box).build(), ellipse.direction)
             : Path();
}

std::optional<std::size_t> ResolvePolyStarVertices(const ShapePolyStar& star, bool isStar,
                                                   std::size_t maxVertices) {
  const double rawPoints = star.points.initialValue();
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
                                                  double outerR, double innerR) {
  const double outerRound = SafeRoundnessFraction(star.outerRoundness.initialValue());
  const double innerRound = SafeRoundnessFraction(star.innerRoundness.initialValue());
  const double magic = isStar ? 0.47829039 : 0.25;
  const double startAngle = DegreesToRadians(star.rotationDeg.initialValue()) - (kPi * 0.5);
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

bool HasPolyStarRoundness(const ShapePolyStar& star, bool isStar) {
  return SafeRoundnessFraction(star.outerRoundness.initialValue()) != 0.0 ||
         (isStar && SafeRoundnessFraction(star.innerRoundness.initialValue()) != 0.0);
}

std::size_t SaturatingPathPointBudget(std::size_t maxVertices) {
  constexpr std::size_t kMaxBudget = std::numeric_limits<std::size_t>::max();
  if (maxVertices > (kMaxBudget - 1u) / 3u) {
    return kMaxBudget;
  }
  return maxVertices * 3u + 1u;
}

Path BuildPolyStarPath(const ShapePolyStar& star, std::size_t maxVertices) {
  const bool isStar = (star.starType == 1);
  const std::optional<std::size_t> vertexCount = ResolvePolyStarVertices(star, isStar, maxVertices);
  const double outerR = std::max(0.0, star.outerRadius.initialValue());
  const double innerR = std::max(0.0, star.innerRadius.initialValue());
  const Vector2d center = star.position.initialValue();
  if (!vertexCount.has_value() || !IsFinitePoint(center) || !std::isfinite(outerR) ||
      !std::isfinite(innerR)) {
    return Path();
  }
  const std::vector<PolyStarVertex> vertices =
      BuildPolyStarVertices(star, isStar, *vertexCount, center, outerR, innerR);
  if (vertices.empty()) {
    return Path();
  }
  const bool hasCurve = HasPolyStarRoundness(star, isStar);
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

Path BuildBezierPath(const ShapePath& shape, std::size_t maxVertices) {
  const BezierShape& bezier = shape.path.initialValue();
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
  return builder.exceededMaximumPoints() ? Path()
                                         : ApplyShapeDirection(builder.build(), shape.direction);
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
  Box2d compBounds;
  std::size_t maxVerticesPerShape = 8192u;
  std::size_t drawCallsUsed = 0;
  std::size_t maxDrawCalls = 8192u;
  std::size_t collectedPathPoints = 0;
  std::size_t emittedPathPoints = 0;
  std::size_t maxEmittedPathPoints = 1024u * 1024u;
  bool limitHit = false;

  bool consumeDrawCall() {
    if (drawCallsUsed >= maxDrawCalls) {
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

void AppendStrokeDashes(const ShapeStroke& stroke, svg::StrokeParams& strokeParams) {
  for (const DashItem& dash : stroke.dashes) {
    const double val = dash.value.initialValue();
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

void DrawFill(RenderContext& ctx, const Path& compound, const ShapeFill& fill) {
  if (fill.hidden || compound.empty()) {
    return;
  }
  const double opacity = std::clamp(fill.opacityPercent.initialValue() / 100.0, 0.0, 1.0);
  if (opacity <= 0.0 || !ctx.consumeDrawCall()) {
    return;
  }
  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = svg::PaintServer::Solid(css::Color(ToRgba(fill.color.initialValue(), opacity)));
  paint.stroke = svg::PaintServer::None{};
  paint.drawFillComponent = true;
  paint.drawStrokeComponent = false;
  ctx.renderer.setPaint(paint);
  svg::PathShape shape;
  shape.path = &compound;
  shape.fillRule = ConvertFillRule(fill.fillRule);
  ctx.renderer.drawPath(shape, svg::StrokeParams{});
}

void DrawStroke(RenderContext& ctx, const Path& compound, const ShapeStroke& stroke) {
  if (stroke.hidden || compound.empty()) {
    return;
  }
  const double width = stroke.width.initialValue();
  const double opacity = std::clamp(stroke.opacityPercent.initialValue() / 100.0, 0.0, 1.0);
  if (width <= 0.0 || !std::isfinite(width) || opacity <= 0.0 || !ctx.consumeDrawCall()) {
    return;
  }
  svg::StrokeParams strokeParams;
  strokeParams.strokeWidth = width;
  strokeParams.lineCap = ConvertLineCap(stroke.lineCap);
  strokeParams.lineJoin = ConvertLineJoin(stroke.lineJoin);
  strokeParams.miterLimit = stroke.miterLimit;
  AppendStrokeDashes(stroke, strokeParams);

  svg::PaintParams paint;
  paint.viewBox = ctx.compBounds;
  paint.fill = svg::PaintServer::None{};
  paint.stroke = svg::PaintServer::Solid(css::Color(ToRgba(stroke.color.initialValue(), opacity)));
  paint.strokeParams = strokeParams;
  paint.drawFillComponent = false;
  paint.drawStrokeComponent = true;
  ctx.renderer.setPaint(paint);
  svg::PathShape shape;
  shape.path = &compound;
  ctx.renderer.drawPath(shape, strokeParams);
}

struct CollectedScope {
  std::vector<Path> paths;
  std::vector<std::size_t> itemIndices;
  double opacity = 1.0;
};

struct ScopeCollector {
  std::vector<CollectedScope> scopes;
  std::unordered_map<std::size_t, std::size_t> indexByScopeId;
  std::size_t nextScopeId = 0;
  std::size_t currentItemIndex = 0;

  void append(std::size_t scopeId, double opacity, Path path) {
    auto [it, inserted] = indexByScopeId.emplace(scopeId, scopes.size());
    if (inserted) {
      scopes.push_back(CollectedScope{.opacity = opacity});
    }
    CollectedScope& scope = scopes[it->second];
    scope.paths.push_back(std::move(path));
    scope.itemIndices.push_back(currentItemIndex);
  }
};

struct RenderEntry {
  enum class Kind : std::uint8_t { Fill, Stroke, Group };
  Kind kind = Kind::Fill;
  std::size_t itemIndex = 0;
  std::size_t scopeCount = 0;
};

void RenderShapeItems(RenderContext& ctx, const std::vector<ShapeItem>& items);

void RenderShapeGroup(RenderContext& ctx, const ShapeGroup& group) {
  const double groupOpacity = NormalizedOpacity(group.transform);
  if (group.hidden || groupOpacity <= 0.0) {
    return;
  }
  ctx.renderer.pushTransform(BuildParentFromLocalTransform(group.transform));
  if (groupOpacity < 1.0) {
    ctx.renderer.pushIsolatedLayer(groupOpacity, svg::MixBlendMode::Normal);
    RenderShapeItems(ctx, group.items);
    ctx.renderer.popIsolatedLayer();
  } else {
    RenderShapeItems(ctx, group.items);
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

bool TryCollectGeometry(RenderContext& ctx, const ShapeItem& item,
                        const Transform2d& enclosingFromLocal, double opacity, std::size_t scopeId,
                        ScopeCollector& collector) {
  Path built;
  if (const auto* rect = std::get_if<ShapeRect>(&item)) {
    built = BuildRectPath(*rect);
  } else if (const auto* ellipse = std::get_if<ShapeEllipse>(&item)) {
    built = BuildEllipsePath(*ellipse);
  } else if (const auto* star = std::get_if<ShapePolyStar>(&item)) {
    built = BuildPolyStarPath(*star, ctx.maxVerticesPerShape);
  } else if (const auto* path = std::get_if<ShapePath>(&item)) {
    built = BuildBezierPath(*path, ctx.maxVerticesPerShape);
  } else {
    return false;
  }
  AppendCollectedPath(ctx, std::move(built), enclosingFromLocal, opacity, scopeId, collector);
  return true;
}

void CollectGroupGeometry(RenderContext& ctx, const ShapeGroup& group,
                          const Transform2d& enclosingFromParent, double enclosingOpacity,
                          std::size_t enclosingScopeId, ScopeCollector& collector) {
  const double localOpacity = NormalizedOpacity(group.transform);
  const double groupOpacity = enclosingOpacity * localOpacity;
  if (group.hidden || groupOpacity <= 0.0 || ctx.limitHit) {
    return;
  }
  const Transform2d enclosingFromGroup =
      BuildParentFromLocalTransform(group.transform) * enclosingFromParent;
  if (!IsFiniteTransform(enclosingFromGroup)) {
    return;
  }
  const std::size_t groupScopeId =
      (localOpacity < 1.0) ? ++collector.nextScopeId : enclosingScopeId;
  for (const ShapeItem& child : group.items) {
    if (ctx.limitHit) {
      return;
    }
    if (TryCollectGeometry(ctx, child, enclosingFromGroup, groupOpacity, groupScopeId, collector)) {
      continue;
    }
    if (const auto* subGroup = std::get_if<std::unique_ptr<ShapeGroup>>(&child);
        subGroup != nullptr && *subGroup != nullptr) {
      CollectGroupGeometry(ctx, **subGroup, enclosingFromGroup, groupOpacity, groupScopeId,
                           collector);
    }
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

bool IsVisiblePaintEntry(const RenderEntry& entry, const ShapeItem& item) {
  if (entry.kind == RenderEntry::Kind::Fill) {
    const ShapeFill& fill = std::get<ShapeFill>(item);
    return !fill.hidden && std::clamp(fill.opacityPercent.initialValue() / 100.0, 0.0, 1.0) > 0.0;
  }
  const ShapeStroke& stroke = std::get<ShapeStroke>(item);
  const double width = stroke.width.initialValue();
  return !stroke.hidden && width > 0.0 && std::isfinite(width) &&
         std::clamp(stroke.opacityPercent.initialValue() / 100.0, 0.0, 1.0) > 0.0;
}

void DrawEntryForScope(RenderContext& ctx, const RenderEntry& entry, const ShapeItem& item,
                       const Path& compound, double scopeOpacity) {
  if (scopeOpacity < 1.0) {
    ctx.renderer.pushIsolatedLayer(scopeOpacity, svg::MixBlendMode::Normal);
  }
  if (entry.kind == RenderEntry::Kind::Fill) {
    DrawFill(ctx, compound, std::get<ShapeFill>(item));
  } else {
    DrawStroke(ctx, compound, std::get<ShapeStroke>(item));
  }
  if (scopeOpacity < 1.0) {
    ctx.renderer.popIsolatedLayer();
  }
}

void EmitRenderEntries(RenderContext& ctx, const std::vector<ShapeItem>& items,
                       const std::vector<CollectedScope>& scopes,
                       const std::vector<RenderEntry>& entries) {
  std::unordered_map<std::uint64_t, Path> compoundCache;
  // SPEC: Lottie Animation Format (Shapes): items render back-to-front (index 0 is frontmost).
  for (auto it = entries.rbegin(); it != entries.rend() && !ctx.limitHit; ++it) {
    const ShapeItem& item = items[it->itemIndex];
    if (it->kind == RenderEntry::Kind::Group) {
      RenderShapeGroup(ctx, *std::get<std::unique_ptr<ShapeGroup>>(item));
      continue;
    }
    if (!IsVisiblePaintEntry(*it, item)) {
      continue;
    }
    for (std::size_t s = it->scopeCount; s-- > 0 && !ctx.limitHit;) {
      const CollectedScope& scope = scopes[s];
      const auto endIt =
          std::lower_bound(scope.itemIndices.begin(), scope.itemIndices.end(), it->itemIndex);
      const std::size_t count = static_cast<std::size_t>(endIt - scope.itemIndices.begin());
      const Path* compound = GetOrBuildCompound(ctx, scope.paths, s, count, compoundCache);
      if (compound != nullptr) {
        DrawEntryForScope(ctx, *it, item, *compound, scope.opacity);
      }
    }
  }
}

void RenderShapeItems(RenderContext& ctx, const std::vector<ShapeItem>& items) {
  // SPEC: Lottie Animation Format (Shapes): paints apply to preceding shapes including subgroups.
  ScopeCollector collector;
  std::vector<RenderEntry> entries;
  const Transform2d identity;
  for (std::size_t i = 0; i < items.size() && !ctx.limitHit; ++i) {
    collector.currentItemIndex = i;
    const ShapeItem& item = items[i];
    if (TryCollectGeometry(ctx, item, identity, 1.0, 0u, collector)) {
      continue;
    }
    if (std::holds_alternative<ShapeFill>(item)) {
      entries.push_back(RenderEntry{RenderEntry::Kind::Fill, i, collector.scopes.size()});
    } else if (std::holds_alternative<ShapeStroke>(item)) {
      entries.push_back(RenderEntry{RenderEntry::Kind::Stroke, i, collector.scopes.size()});
    } else if (const auto* groupPtr = std::get_if<std::unique_ptr<ShapeGroup>>(&item);
               groupPtr != nullptr && *groupPtr != nullptr) {
      entries.push_back(RenderEntry{RenderEntry::Kind::Group, i, 0u});
      CollectGroupGeometry(ctx, **groupPtr, identity, 1.0, 0u, collector);
    }
  }
  EmitRenderEntries(ctx, items, collector.scopes, entries);
}

Transform2d ComputeCompFromLayerTransform(const AnimationData& data, const Layer& layer) {
  Transform2d compFromLayer = BuildParentFromLocalTransform(layer.transform);
  std::optional<int> parentIndex = layer.parentIndex;
  for (std::size_t depth = 0; depth < data.layers.size() && parentIndex.has_value(); ++depth) {
    const auto it = data.layerIndexToSlot.find(*parentIndex);
    if (it == data.layerIndexToSlot.end()) {
      break;
    }
    const Layer& parent = data.layers[it->second];
    const Transform2d grandparentFromParent = BuildParentFromLocalTransform(parent.transform);
    compFromLayer = compFromLayer * grandparentFromParent;
    parentIndex = parent.parentIndex;
  }
  return IsFiniteTransform(compFromLayer) ? compFromLayer : Transform2d();
}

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

void RenderLayer(RenderContext& ctx, const AnimationData& data, const Layer& layer) {
  if (layer.type != LayerType::Solid && layer.type != LayerType::Shape) {
    return;
  }
  const double opacity = NormalizedOpacity(layer.transform);
  if (opacity <= 0.0) {
    return;
  }
  ctx.renderer.pushTransform(ComputeCompFromLayerTransform(data, layer));
  if (opacity < 1.0) {
    ctx.renderer.pushIsolatedLayer(opacity, svg::MixBlendMode::Normal);
  }
  if (layer.type == LayerType::Solid) {
    RenderSolidLayer(ctx, layer);
  } else {
    RenderShapeItems(ctx, layer.shapes);
  }
  if (opacity < 1.0) {
    ctx.renderer.popIsolatedLayer();
  }
  ctx.renderer.popTransform();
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
      .compBounds = compBounds,
      .maxVerticesPerShape = data.maxVerticesPerShape,
      .maxDrawCalls = data.maxDrawCallsPerFrame,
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
  // SPEC: Lottie Animation Format (Layers): layers draw back-to-front (index 0 is frontmost).
  for (auto it = data.layers.rbegin(); it != data.layers.rend() && !ctx.limitHit; ++it) {
    if (!it->hidden && renderFrame >= it->inPoint && renderFrame < it->outPoint) {
      RenderLayer(ctx, data, *it);
    }
  }
  renderer.popClip();
  renderer.popTransform();
  renderer.popClip();
  return !ctx.limitHit;
}

}  // namespace donner::lottie
