#include "donner/svg/components/animation/AnimationMotion.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "donner/base/FormatNumber.h"
#include "donner/base/MathUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Path.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationBaseValue.h"
#include "donner/svg/components/animation/AnimationReference.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/animation/AnimationValueSampler.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/shape/CircleComponent.h"
#include "donner/svg/components/shape/EllipseComponent.h"
#include "donner/svg/components/shape/LineComponent.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/components/shape/PolyComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/parser/PathParser.h"
#include "donner/svg/parser/PointsListParser.h"
#include "donner/svg/properties/PropertyParsing.h"

namespace donner::svg::components {
namespace {

std::string CopyMotionSource(std::string_view source, AnimationResourceBudget& budget) {
  if (source.size() > AnimationResourceBudget::kMaximumPathValueBytes ||
      !budget.reserveGeometryWork(source.size())) {
    return {};
  }
  return std::string(source);
}

std::optional<Path> CopyMotionSpline(const Path& spline, AnimationResourceBudget& budget) {
  const auto bytes = spline.retainedBytes();
  if (!bytes || *bytes > AnimationResourceBudget::kMaximumPathValueBytes ||
      !budget.reserveOutput(*bytes) || !budget.reserveGeometryWork(spline.verbCount())) {
    return std::nullopt;
  }
  return spline;
}

bool HasAnimatedPathData(Registry& registry, Entity target) {
  const auto* animated = registry.try_get<AnimatedValuesComponent>(target);
  return animated && animated->overrides.contains("d");
}

bool IsMPathBasicShape(ElementType type) {
  constexpr std::array kBasicShapes = {
      ElementType::Rect, ElementType::Circle,   ElementType::Ellipse,
      ElementType::Line, ElementType::Polyline, ElementType::Polygon,
  };
  return std::ranges::find(kBasicShapes, type) != kBasicShapes.end();
}

Lengthd::Extent MotionLengthExtent(std::string_view name) {
  constexpr std::array<std::string_view, 6> kHorizontal = {"x", "width", "cx", "rx", "x1", "x2"};
  constexpr std::array<std::string_view, 6> kVertical = {"y", "height", "cy", "ry", "y1", "y2"};
  if (std::ranges::find(kHorizontal, name) != kHorizontal.end()) {
    return Lengthd::Extent::X;
  }
  if (std::ranges::find(kVertical, name) != kVertical.end()) {
    return Lengthd::Extent::Y;
  }
  return Lengthd::Extent::Mixed;
}

FontMetrics ResolveMotionFontMetrics(Registry& registry, Entity target, const Box2d& viewport) {
  FontMetrics metrics = LayoutSystem::resolveFontMetrics(registry, target, viewport);
  const auto* ctx = registry.ctx().find<SVGDocumentContext>();
  if (!ctx) {
    return metrics;
  }
  if (ctx->canvasSize) {
    metrics.viewportSize =
        Vector2d(static_cast<double>(ctx->canvasSize->x), static_cast<double>(ctx->canvasSize->y));
  }
  if (ctx->rootEntity != entt::null) {
    const auto* rootStyle = registry.try_get<ComputedStyleComponent>(ctx->rootEntity);
    if (rootStyle && rootStyle->properties()) {
      metrics.rootFontSize = rootStyle->properties()->fontSize.get().value().toPixels(
          Box2d(), FontMetrics(), Lengthd::Extent::Mixed);
      metrics.rootVerticalWritingMode =
          isVertical(rootStyle->properties()->writingMode.get().value());
    }
  }
  return metrics;
}

void ApplyMotionLengthProperty(Registry& registry, Entity target, std::string_view name,
                               Property<Lengthd>& property, AnimationValueContext context) {
  context.extent = MotionLengthExtent(name);
  if (const auto value =
          ResolveContextualLength(registry, target, name, property.getOr(Lengthd()), context)) {
    property.substitute(*value);
    property.specificity = css::Specificity::Animation();
  }
}

template <typename Properties>
Lengthd MotionAutoLength(const Properties& bases, std::string_view name,
                         const AnimationValueContext& context) {
  if constexpr (std::is_same_v<Properties, RectProperties> ||
                std::is_same_v<Properties, EllipseProperties>) {
    Properties copy = bases;
    if (name == "rx") {
      copy.rx.clear();
      return std::get<0>(copy.calculateRx(context.viewBox, context.fontMetrics));
    }
    if (name == "ry") {
      copy.ry.clear();
      return std::get<0>(copy.calculateRy(context.viewBox, context.fontMetrics));
    }
  }
  return Lengthd();
}

template <typename Properties>
void ApplyMotionAutoLengthProperty(Registry& registry, Entity target, const Properties& bases,
                                   std::string_view name, Property<Lengthd>& property,
                                   AnimationValueContext context, AnimationResourceBudget& budget) {
  const auto recipe = ContextualLengthFor(registry, target, name);
  if (!recipe || !budget.reserveContextualWork(recipe->evaluationWork)) {
    return;
  }
  context.extent = MotionLengthExtent(name);
  const Lengthd autoLength = MotionAutoLength(bases, name, context);
  const bool baseIsAuto = property.getStoredValue() == nullptr;
  const auto sampled = SampleContextualLengthOrAutoRecipe(*recipe, property.getOr(autoLength),
                                                          autoLength, context, baseIsAuto);
  if (!sampled) {
    return;
  }
  property.substitute(sampled->isAuto ? property.getInitialFn() : sampled->length);
  property.specificity = css::Specificity::Animation();
}

template <typename Properties, typename Computed>
Properties EffectiveMotionShapeProperties(Registry& registry, Entity target,
                                          const Properties& authored,
                                          AnimationResourceBudget& budget) {
  Properties properties = authored;
  const auto* style = registry.try_get<ComputedStyleComponent>(target);
  if (!style || !style->properties()) {
    return properties;
  }
  const std::size_t bytes = style->properties()->complexPropertyBytes();
  if (bytes <= AnimationResourceBudget::kMaximumContextualWork / 6 &&
      budget.reserveContextualWork(bytes * 6)) {
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    Computed computed(properties, style->properties()->unparsedProperties, disabledSink);
    properties = computed.properties;
  }
  return properties;
}

bool AreFinite(std::initializer_list<double> values) {
  return std::ranges::all_of(values, [](double value) { return std::isfinite(value); });
}

std::optional<Path> BuildCircleMotionPath(Registry& registry, Entity target,
                                          const AnimationValueContext& context,
                                          AnimationResourceBudget& budget) {
  const auto* circle = registry.try_get<CircleComponent>(target);
  if (!circle) {
    return std::nullopt;
  }
  CircleProperties properties =
      EffectiveMotionShapeProperties<CircleProperties, ComputedCircleComponent>(
          registry, target, circle->properties, budget);
  ApplyMotionLengthProperty(registry, target, "cx", properties.cx, context);
  ApplyMotionLengthProperty(registry, target, "cy", properties.cy, context);
  ApplyMotionLengthProperty(registry, target, "r", properties.r, context);
  const double cx = properties.cx.get().value().toPixels(context.viewBox, context.fontMetrics,
                                                         Lengthd::Extent::X);
  const double cy = properties.cy.get().value().toPixels(context.viewBox, context.fontMetrics,
                                                         Lengthd::Extent::Y);
  const double r = properties.r.get().value().toPixels(context.viewBox, context.fontMetrics);
  if (!AreFinite({cx, cy, r, cx - r, cx + r, cy - r, cy + r}) || !(r > 0.0)) {
    return std::nullopt;
  }
  return CopyMotionSpline(PathBuilder().addCircle(Vector2d(cx, cy), r).build(), budget);
}

std::optional<Path> BuildEllipseMotionPath(Registry& registry, Entity target,
                                           const AnimationValueContext& context,
                                           AnimationResourceBudget& budget) {
  const auto* ellipse = registry.try_get<EllipseComponent>(target);
  if (!ellipse) {
    return std::nullopt;
  }
  const EllipseProperties bases =
      EffectiveMotionShapeProperties<EllipseProperties, ComputedEllipseComponent>(
          registry, target, ellipse->properties, budget);
  EllipseProperties properties = bases;
  ApplyMotionLengthProperty(registry, target, "cx", properties.cx, context);
  ApplyMotionLengthProperty(registry, target, "cy", properties.cy, context);
  ApplyMotionAutoLengthProperty(registry, target, bases, "rx", properties.rx, context, budget);
  ApplyMotionAutoLengthProperty(registry, target, bases, "ry", properties.ry, context, budget);
  const double cx = properties.cx.get().value().toPixels(context.viewBox, context.fontMetrics,
                                                         Lengthd::Extent::X);
  const double cy = properties.cy.get().value().toPixels(context.viewBox, context.fontMetrics,
                                                         Lengthd::Extent::Y);
  const double rx = std::get<1>(properties.calculateRx(context.viewBox, context.fontMetrics));
  const double ry = std::get<1>(properties.calculateRy(context.viewBox, context.fontMetrics));
  if (!AreFinite({cx, cy, rx, ry, cx - rx, cx + rx, cy - ry, cy + ry, cx * 2.0, cy * 2.0, rx * 2.0,
                  ry * 2.0}) ||
      !(rx > 0.0 && ry > 0.0)) {
    return std::nullopt;
  }
  const Vector2d center(cx, cy);
  const Vector2d radius(rx, ry);
  return CopyMotionSpline(PathBuilder().addEllipse(Box2d(center - radius, center + radius)).build(),
                          budget);
}

std::optional<Path> BuildRectMotionPath(Registry& registry, Entity target,
                                        const AnimationValueContext& context,
                                        AnimationResourceBudget& budget) {
  const auto* rect = registry.try_get<RectComponent>(target);
  if (!rect) {
    return std::nullopt;
  }
  const RectProperties bases =
      EffectiveMotionShapeProperties<RectProperties, ComputedRectComponent>(
          registry, target, rect->properties, budget);
  RectProperties properties = bases;
  ApplyMotionLengthProperty(registry, target, "x", properties.x, context);
  ApplyMotionLengthProperty(registry, target, "y", properties.y, context);
  ApplyMotionAutoLengthProperty(registry, target, bases, "width", properties.width, context,
                                budget);
  ApplyMotionAutoLengthProperty(registry, target, bases, "height", properties.height, context,
                                budget);
  ApplyMotionAutoLengthProperty(registry, target, bases, "rx", properties.rx, context, budget);
  ApplyMotionAutoLengthProperty(registry, target, bases, "ry", properties.ry, context, budget);
  const double x =
      properties.x.get().value().toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::X);
  const double y =
      properties.y.get().value().toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::Y);
  const double w = properties.width.get().value().toPixels(context.viewBox, context.fontMetrics,
                                                           Lengthd::Extent::X);
  const double h = properties.height.get().value().toPixels(context.viewBox, context.fontMetrics,
                                                            Lengthd::Extent::Y);
  if (!AreFinite({x, y, w, h, x + w, y + h}) || !(w > 0.0 && h > 0.0)) {
    return std::nullopt;
  }
  const Box2d box(Vector2d(x, y), Vector2d(x + w, y + h));
  if (!properties.rx.isSpecified() && !properties.ry.isSpecified()) {
    return CopyMotionSpline(PathBuilder().addRect(box).build(), budget);
  }
  const double rx = std::clamp(
      std::get<1>(properties.calculateRx(context.viewBox, context.fontMetrics)), 0.0, w * 0.5);
  const double ry = std::clamp(
      std::get<1>(properties.calculateRy(context.viewBox, context.fontMetrics)), 0.0, h * 0.5);
  if (!AreFinite({rx, ry})) {
    return std::nullopt;
  }
  return CopyMotionSpline(PathBuilder().addRoundedRect(box, rx, ry).build(), budget);
}

void ApplyLineLengthOverride(Registry& registry, Entity target, std::string_view name,
                             Lengthd& field, AnimationValueContext context) {
  context.extent = MotionLengthExtent(name);
  if (const auto value = ResolveContextualLength(registry, target, name, field, context)) {
    field = *value;
  }
}

std::optional<Path> BuildLineMotionPath(Registry& registry, Entity target,
                                        const AnimationValueContext& context,
                                        AnimationResourceBudget& budget) {
  const auto* line = registry.try_get<LineComponent>(target);
  if (!line) {
    return std::nullopt;
  }
  LineComponent effective = *line;
  ApplyLineLengthOverride(registry, target, "x1", effective.x1, context);
  ApplyLineLengthOverride(registry, target, "y1", effective.y1, context);
  ApplyLineLengthOverride(registry, target, "x2", effective.x2, context);
  ApplyLineLengthOverride(registry, target, "y2", effective.y2, context);
  const Vector2d start(
      effective.x1.toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::X),
      effective.y1.toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::Y));
  const Vector2d end(
      effective.x2.toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::X),
      effective.y2.toPixels(context.viewBox, context.fontMetrics, Lengthd::Extent::Y));
  if (!AreFinite({start.x, start.y, end.x, end.y})) {
    return std::nullopt;
  }
  return CopyMotionSpline(PathBuilder().moveTo(start).lineTo(end).build(), budget);
}

std::optional<std::vector<Vector2d>> ParseAnimatedPolyPoints(Registry& registry, Entity target,
                                                             AnimationResourceBudget& budget,
                                                             bool& hasOverride) {
  const auto* animated = registry.try_get<AnimatedValuesComponent>(target);
  const auto it =
      animated ? animated->overrides.find("points") : decltype(animated->overrides.end()){};
  if (!animated || it == animated->overrides.end()) {
    return std::nullopt;
  }
  hasOverride = true;
  if (it->second.size() > AnimationResourceBudget::kMaximumPathValueBytes ||
      !budget.reserveSourceBytes(it->second.size())) {
    return std::nullopt;
  }
  const auto parsed = parser::PointsListParser::Parse(it->second);
  return parsed.hasError() ? std::nullopt : std::optional(parsed.result());
}

std::optional<Path> BuildPolyMotionPath(Registry& registry, Entity target,
                                        AnimationResourceBudget& budget) {
  const auto* poly = registry.try_get<PolyComponent>(target);
  if (!poly) {
    return std::nullopt;
  }
  bool hasOverride = false;
  const std::optional<std::vector<Vector2d>> overridePoints =
      ParseAnimatedPolyPoints(registry, target, budget, hasOverride);
  if (hasOverride && !overridePoints) {
    return std::nullopt;
  }
  const std::vector<Vector2d>* points = overridePoints ? &*overridePoints : &poly->points;
  if (points->empty() || !budget.reserveGeometryWork(points->size()) ||
      !std::ranges::all_of(*points, [](const Vector2d& point) {
        return std::isfinite(point.x) && std::isfinite(point.y);
      })) {
    return std::nullopt;
  }
  PathBuilder builder;
  builder.moveTo(points->front());
  for (std::size_t i = 1; i < points->size(); ++i) {
    builder.lineTo((*points)[i]);
  }
  if (poly->type == PolyComponent::Type::Polygon) {
    builder.closePath();
  }
  return CopyMotionSpline(builder.build(), budget);
}

std::optional<Path> BasicShapeMotionPath(Registry& registry, Entity target, ElementType elementType,
                                         AnimationResourceBudget& budget) {
  const EntityHandle handle(registry, target);
  AnimationValueContext context;
  context.viewBox = LayoutSystem().getViewBox(handle);
  context.fontMetrics = ResolveMotionFontMetrics(registry, target, context.viewBox);
  switch (elementType) {
    case ElementType::Circle: return BuildCircleMotionPath(registry, target, context, budget);
    case ElementType::Ellipse: return BuildEllipseMotionPath(registry, target, context, budget);
    case ElementType::Rect: return BuildRectMotionPath(registry, target, context, budget);
    case ElementType::Line: return BuildLineMotionPath(registry, target, context, budget);
    case ElementType::Polyline:
    case ElementType::Polygon: return BuildPolyMotionPath(registry, target, budget);
    default: return std::nullopt;
  }
}

std::optional<RcString> ResolveAnimatedMPathHref(Registry& registry, Entity child,
                                                 bool hasAuthoredHref,
                                                 AnimationResourceBudget& budget, bool& rejected) {
  const auto* values = registry.try_get<AnimatedValuesComponent>(child);
  if (!values) {
    return std::nullopt;
  }
  auto it = values->overrides.find("href");
  if (it == values->overrides.end() && !hasAuthoredHref) {
    it = values->overrides.find("xlink:href");
  }
  if (it == values->overrides.end()) {
    return std::nullopt;
  }
  if (it->second.size() > Reference::kMaximumHrefBytes ||
      !budget.reserveSourceBytes(it->second.size())) {
    rejected = true;
    return std::nullopt;
  }
  return RcString(it->second);
}

std::optional<RcString> ResolveMPathHref(Registry& registry, Entity child,
                                         const MPathComponent& reference,
                                         AnimationResourceBudget& budget, bool& rejected) {
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(child);
  std::optional<RcString> authoredHref =
      attributes ? attributes->getAttribute("href") : std::nullopt;
  if (const auto animatedHref =
          ResolveAnimatedMPathHref(registry, child, authoredHref.has_value(), budget, rejected)) {
    authoredHref = animatedHref;
  }
  if (rejected) {
    return std::nullopt;
  }
  if (!authoredHref && attributes) {
    authoredHref = xml::components::FindXLinkAttribute(registry, child, *attributes, "href");
  }
  if (authoredHref) {
    return authoredHref;
  }
  return attributes ? std::nullopt : std::optional<RcString>(RcString(reference.href));
}

std::optional<std::string> ResolvePathElementSource(Registry& registry, Entity target,
                                                    AnimationResourceBudget& budget,
                                                    std::optional<Path>& suppliedPath) {
  const auto data = CascadedAnimationPathData(registry, target, budget);
  if (!data) {
    return std::string{};
  }
  if (const auto* path = registry.try_get<PathComponent>(target);
      path && path->splineOverride && !HasAnimatedPathData(registry, target)) {
    suppliedPath = CopyMotionSpline(*path->splineOverride, budget);
    return suppliedPath ? std::nullopt : std::optional(std::string{});
  }
  return CopyMotionSource(std::string_view(*data), budget);
}

std::optional<std::string> ResolveMPathTargetSource(Registry& registry, Entity child,
                                                    const MPathComponent& reference,
                                                    AnimationResourceBudget& budget,
                                                    std::optional<Path>& suppliedPath) {
  bool rejected = false;
  const std::optional<RcString> authoredHref =
      ResolveMPathHref(registry, child, reference, budget, rejected);
  const std::string_view href = authoredHref ? std::string_view(*authoredHref) : std::string_view{};
  if (rejected || !budget.reserveGeometryWork(href.size())) {
    return std::string{};
  }
  const auto target = FindAnimationReferenceByUrl(registry, href, budget);
  const auto* type = registry.try_get<ElementTypeComponent>(target);
  if (!type || !IsAnimationInSvgNamespace(registry, target)) {
    return std::string{};
  }
  if (IsMPathBasicShape(type->type())) {
    suppliedPath = BasicShapeMotionPath(registry, target, type->type(), budget);
    return suppliedPath ? std::nullopt : std::optional(std::string{});
  }
  if (type->type() != ElementType::Path) {
    return std::string{};
  }
  return ResolvePathElementSource(registry, target, budget, suppliedPath);
}

std::optional<std::string> MotionPathSource(Registry& registry, Entity entity,
                                            const AnimateMotionComponent& motion,
                                            AnimationResourceBudget& budget,
                                            std::optional<Path>& suppliedPath) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  std::size_t visited = 0;
  for (Entity child = tree ? tree->firstChild() : entt::null; child != entt::null;
       child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
    if (++visited > AnimationResourceBudget::kMaximumAnimations) {
      return std::string{};
    }
    const auto* reference = registry.try_get<MPathComponent>(child);
    if (!reference || !IsAnimationInSvgNamespace(registry, child)) {
      continue;
    }
    return ResolveMPathTargetSource(registry, child, *reference, budget, suppliedPath);
  }
  return motion.path ? std::optional(CopyMotionSource(*motion.path, budget)) : std::nullopt;
}

/// The points of `values`, or of `from`, `to` and `by`. Empty if one of them is invalid or missing.
std::vector<Vector2d> ImplicitMotionPoints(const AnimateMotionComponent& motion,
                                           const AnimationValueContext& context) {
  std::vector<Vector2d> points;
  for (const auto& value : motion.values) {
    const auto point = ParseAnimationCoordinatePair(value, context);
    if (!point) {
      return {};
    }
    points.push_back(*point);
  }
  if (!points.empty()) {
    return points;
  }
  const auto from = motion.from ? ParseAnimationCoordinatePair(*motion.from, context)
                                : std::optional(Vector2d::Zero());
  const auto& end = motion.to ? motion.to : motion.by;
  const auto target = end ? ParseAnimationCoordinatePair(*end, context) : std::nullopt;
  if (!from || !target) {
    return {};
  }
  return {*from, motion.to ? *target : *from + *target};
}

std::optional<Path> ImplicitMotionPath(const AnimateMotionComponent& motion,
                                       const AnimationValueContext& context) {
  const std::vector<Vector2d> points = ImplicitMotionPoints(motion, context);
  if (points.empty()) {
    return std::nullopt;
  }
  PathBuilder builder;
  builder.moveTo(points.front());
  if (points.size() == 1) {
    builder.lineTo(points.front());
  }
  for (std::size_t i = 1; i < points.size(); ++i) {
    builder.lineTo(points[i]);
  }
  return builder.build();
}

std::optional<std::vector<double>> AuthoredMotionTimingPoints(
    const Path& path, const Path::MeasuredPath& measured,
    std::span<const double> segmentEndDistances) {
  std::vector<double> points;
  points.reserve(segmentEndDistances.size() + 1);
  points.push_back(0);
  std::size_t segmentIndex = 0;
  const std::span<const Path::Command> commands = path.commands();
  for (std::size_t i = 0; i < commands.size(); ++i) {
    if (commands[i].verb == Path::Verb::MoveTo) {
      continue;
    }
    if (segmentIndex >= segmentEndDistances.size()) {
      return std::nullopt;
    }
    const double endDistance = segmentEndDistances[segmentIndex++];
    // INVARIANT: The last arc of an ellipse or a rounded rect is internal only for markers. It
    // still ends a timing segment, so do not skip its end point here.
    const bool endsBeforeClose =
        i + 1 < commands.size() && commands[i + 1].verb == Path::Verb::ClosePath;
    if (!commands[i].isInternal || endsBeforeClose) {
      points.push_back(measured.pathLength() > 0 ? endDistance / measured.pathLength() : 0);
    }
  }
  return segmentIndex == segmentEndDistances.size() ? std::optional(std::move(points))
                                                    : std::nullopt;
}

std::optional<double> MotionDistance(const AnimateMotionComponent& motion, const Path& path,
                                     const Path::MeasuredPath& measured,
                                     std::span<const double> segmentEndDistances, double progress) {
  if (motion.calcMode == CalcMode::Paced) {
    return progress * measured.pathLength();
  }
  std::vector<double> points = motion.keyPoints;
  if (!points.empty()) {
    if (points.size() != motion.keyTimes.size() ||
        !std::all_of(points.begin(), points.end(),
                     [](double p) { return std::isfinite(p) && p >= 0 && p <= 1; })) {
      return std::nullopt;
    }
  } else {
    auto authoredPoints = AuthoredMotionTimingPoints(path, measured, segmentEndDistances);
    if (!authoredPoints) {
      return std::nullopt;
    }
    points = std::move(*authoredPoints);
  }
  const auto segment = SelectAnimationSegment(progress, points.size(), motion);
  if (!segment) {
    return std::nullopt;
  }
  return (points[segment->from] +
          (points[segment->to] - points[segment->from]) * segment->progress) *
         measured.pathLength();
}

std::optional<double> RotateAttributeAngle(const AnimateMotionComponent& motion, double tangent) {
  if (motion.rotate == "auto") {
    return tangent * MathConstants<double>::kRadToDeg;
  }
  if (motion.rotate == "auto-reverse") {
    return tangent * MathConstants<double>::kRadToDeg + 180;
  }
  const auto number = donner::parser::NumberParser::Parse(motion.rotate);
  if (number.hasError() || number.result().consumedChars != motion.rotate.size() ||
      !std::isfinite(number.result().number)) {
    return std::nullopt;
  }
  return number.result().number;
}

bool IsExactlyZeroVector(Vector2d vector) {
  return vector.x == 0 && vector.y == 0;
}

std::optional<Vector2d> FirstNonzeroVector(Vector2d first, Vector2d second, Vector2d third) {
  for (const Vector2d candidate : {first, second, third}) {
    if (!IsExactlyZeroVector(candidate)) {
      return candidate;
    }
  }
  return std::nullopt;
}

std::optional<Vector2d> MotionCommandEndpointTangent(const Path& path, std::size_t selectedSegment,
                                                     bool atEnd) {
  const auto commands = path.commands();
  const auto points = path.points();
  Vector2d current;
  Vector2d subpathStart;
  bool hasCurrent = false;
  std::size_t segmentIndex = 0;
  for (const Path::Command& command : commands) {
    if (command.verb == Path::Verb::MoveTo) {
      current = points[command.pointIndex];
      subpathStart = current;
      hasCurrent = true;
      continue;
    }
    if (!hasCurrent) {
      return std::nullopt;
    }

    const Vector2d start = current;
    Vector2d end;
    std::optional<Vector2d> tangent;
    switch (command.verb) {
      case Path::Verb::MoveTo: UTILS_UNREACHABLE();
      case Path::Verb::LineTo:
        end = points[command.pointIndex];
        tangent = end - start;
        break;
      case Path::Verb::QuadTo: {
        const Vector2d control = points[command.pointIndex];
        end = points[command.pointIndex + 1];
        tangent = atEnd ? FirstNonzeroVector(end - control, end - start, {})
                        : FirstNonzeroVector(control - start, end - start, {});
        break;
      }
      case Path::Verb::CurveTo: {
        const Vector2d firstControl = points[command.pointIndex];
        const Vector2d secondControl = points[command.pointIndex + 1];
        end = points[command.pointIndex + 2];
        tangent =
            atEnd ? FirstNonzeroVector(end - secondControl, end - firstControl, end - start)
                  : FirstNonzeroVector(firstControl - start, secondControl - start, end - start);
        break;
      }
      case Path::Verb::ClosePath:
        end = subpathStart;
        tangent = end - start;
        break;
    }
    if (segmentIndex++ == selectedSegment) {
      return tangent;
    }
    current = end;
  }
  return std::nullopt;
}

bool SegmentHasPositiveLength(std::span<const double> segmentEndDistances, std::size_t segment) {
  const double start = segment == 0 ? 0 : segmentEndDistances[segment - 1];
  return segmentEndDistances[segment] > start;
}

bool IsSameMotionDistance(double lhs, double rhs) {
  if (lhs == rhs) {
    return true;
  }
  const double scale = std::max(std::abs(lhs), std::abs(rhs));
  return std::abs(lhs - rhs) <= scale * std::numeric_limits<double>::epsilon() * 8;
}

std::optional<std::pair<std::size_t, bool>> MotionBoundarySegment(
    std::span<const double> segmentEndDistances, double distance) {
  const auto selected =
      std::lower_bound(segmentEndDistances.begin(), segmentEndDistances.end(), distance);
  if (selected == segmentEndDistances.end()) {
    return std::nullopt;
  }
  const std::size_t selectedSegment =
      static_cast<std::size_t>(selected - segmentEndDistances.begin());
  const double startDistance = selectedSegment == 0 ? 0 : segmentEndDistances[selectedSegment - 1];
  if (IsSameMotionDistance(distance, startDistance) && !IsSameMotionDistance(distance, *selected)) {
    return std::pair(selectedSegment, false);
  }
  if (!IsSameMotionDistance(distance, *selected)) {
    return std::nullopt;
  }

  for (std::size_t following = selectedSegment + 1; following < segmentEndDistances.size();
       ++following) {
    if (SegmentHasPositiveLength(segmentEndDistances, following)) {
      return std::pair(following, false);
    }
  }
  for (std::size_t incoming = segmentEndDistances.size(); incoming-- > 0;) {
    if (SegmentHasPositiveLength(segmentEndDistances, incoming)) {
      return std::pair(incoming, true);
    }
  }
  return std::nullopt;
}

std::optional<double> MotionEndpointTangentAngle(const Path& path,
                                                 std::span<const double> segmentEndDistances,
                                                 double distance) {
  const auto selected = MotionBoundarySegment(segmentEndDistances, distance);
  if (!selected) {
    return std::nullopt;
  }
  const auto tangent = MotionCommandEndpointTangent(path, selected->first, selected->second);
  if (!tangent || IsExactlyZeroVector(*tangent)) {
    return std::nullopt;
  }
  return std::atan2(tangent->y, tangent->x);
}

std::optional<Path> ParseMotionPathSource(const std::optional<std::string>& source) {
  if (!source || source->empty() ||
      source->size() > AnimationResourceBudget::kMaximumPathValueBytes) {
    return std::nullopt;
  }
  auto parsed = parser::PathParser::Parse(*source);
  return parsed.hasError() ? std::nullopt : std::optional(std::move(parsed.result()));
}

std::optional<Path> ResolveMotionPath(Registry& registry, Entity entity,
                                      const AnimateMotionComponent& motion,
                                      const AnimationValueContext& context,
                                      AnimationResourceBudget& budget, bool& additive) {
  std::optional<Path> path;
  const auto source = MotionPathSource(registry, entity, motion, budget, path);
  if (!path && source) {
    return ParseMotionPathSource(source);
  }
  if (!path) {
    path = ImplicitMotionPath(motion, context);
    additive =
        additive || (motion.values.empty() && !motion.from && !motion.to && motion.by.has_value());
  }
  return path;
}

bool AccumulateMotion(const AnimateMotionComponent& motion, const Path& path, double iteration,
                      const Path::MeasuredPath& measured,
                      std::span<const double> segmentEndDistances, Path::PointOnPath& sample) {
  if (!motion.accumulate || !(iteration > 0)) {
    return true;
  }
  const auto finalDistance = MotionDistance(motion, path, measured, segmentEndDistances, 1);
  if (!finalDistance) {
    return false;
  }
  const auto last = measured.pointAtArcLength(*finalDistance);
  if (!last.valid) {
    return false;
  }
  sample.point += last.point * iteration;
  return true;
}

/// The rotation in degrees at \p distance on \p path, where the direction of the path is
/// \p pathAngle radians. Returns nullopt if `rotate` is invalid.
std::optional<double> MotionAngle(const AnimateMotionComponent& motion, const Path& path,
                                  std::span<const double> segmentEndDistances, double distance,
                                  double pathAngle) {
  if (motion.rotate == "auto" || motion.rotate == "auto-reverse") {
    pathAngle = MotionEndpointTangentAngle(path, segmentEndDistances, distance).value_or(pathAngle);
  }
  return RotateAttributeAngle(motion, pathAngle);
}

std::string FormatMotionTransform(const Vector2d& point, double angle) {
  std::string result = "translate(";
  result += donner::detail::FormatNumberForSVG(point.x);
  result += ", ";
  result += donner::detail::FormatNumberForSVG(point.y);
  result.push_back(')');
  if (angle != 0) {
    result += " rotate(";
    result += donner::detail::FormatNumberForSVG(angle);
    result.push_back(')');
  }
  return result;
}

}  // namespace

SampledAnimationMotion SampleAnimationMotion(Registry& registry, Entity entity,
                                             const AnimateMotionComponent& motion, double progress,
                                             double iteration, const AnimationValueContext& context,
                                             AnimationResourceBudget& budget) {
  if (!motion.valid) {
    return {};
  }
  bool additive = motion.additive;
  const auto path = ResolveMotionPath(registry, entity, motion, context, budget, additive);
  if (!path) {
    return {};
  }
  const auto measured = path->measure(budget.remainingGeometryWork());
  if (!budget.reserveGeometryWork(measured.measurementWorkUnits()) || !measured.valid()) {
    return {};
  }
  const std::vector<double> segmentEndDistances = measured.segmentEndDistances();
  const auto distance = MotionDistance(motion, *path, measured, segmentEndDistances, progress);
  if (!distance) {
    return {};
  }
  auto sample = measured.pointAtArcLength(*distance);
  if (!sample.valid) {
    return {};
  }
  if (!AccumulateMotion(motion, *path, iteration, measured, segmentEndDistances, sample)) {
    return {};
  }
  const auto angle = MotionAngle(motion, *path, segmentEndDistances, *distance, sample.angle);
  if (!angle || !std::isfinite(sample.point.x) || !std::isfinite(sample.point.y)) {
    return {};
  }
  return {FormatMotionTransform(sample.point, *angle), additive};
}

}  // namespace donner::svg::components
