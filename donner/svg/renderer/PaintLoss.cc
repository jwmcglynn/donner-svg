#include "donner/svg/renderer/PaintLoss.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <variant>

#include "donner/base/MathUtils.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/core/Gradient.h"

namespace donner::svg {
namespace {

/// \p value scaled so that its larger component is 1, or \p value if it is zero.
Vector2d Normalized(const Vector2d& value) {
  const double largest = std::max(std::abs(value.x), std::abs(value.y));
  return largest == 0.0 ? value : Vector2d(value.x / largest, value.y / largest);
}

/// Whether an area of \p size device pixels can change a pixel. A pixel that is covered by less
/// than half of a level keeps its value.
bool HasVisibleArea(const Vector2d& size) {
  constexpr double kSmallestCoverage = 0.5 / 255.0;
  return std::min(size.x, 1.0) * std::min(size.y, 1.0) >= kSmallestCoverage;
}

/// \p surfaceBox, or a box without limits if it does not tell the place of its shape.
Box2d KnownBounds(const Box2d& surfaceBox) {
  return HasKnownPlace(surfaceBox) ? surfaceBox : UnclippedBounds();
}

/// The common part of \p a and \p b, or nullopt if it has no area.
std::optional<Box2d> Overlap(const Box2d& a, const Box2d& b) {
  const Box2d box(Vector2d(std::max(a.topLeft.x, b.topLeft.x), std::max(a.topLeft.y, b.topLeft.y)),
                  Vector2d(std::min(a.bottomRight.x, b.bottomRight.x),
                           std::min(a.bottomRight.y, b.bottomRight.y)));
  return box.width() > 0.0 && box.height() > 0.0 ? std::optional(box) : std::nullopt;
}

/**
 * Box of the area that \p shapes cover, or nullopt if they cover none.
 *
 * INVARIANT: Read the records from the last one, as the renderers do. A shape, or the counted
 * records of a group, follows the records of the clip that applies only to it, which have greater
 * layers.
 */
std::optional<Box2d> CoverageBounds(std::span<const ClipPathShape> shapes,
                                    const Transform2d& surfaceFromClipPath) {
  std::optional<Box2d> covered;
  while (!shapes.empty()) {
    const ClipPathShape& shape = shapes.back();
    shapes = shapes.first(shapes.size() - 1);
    const auto takeBounds = [&](std::size_t count) {
      const std::span<const ClipPathShape> taken = shapes.last(count);
      shapes = shapes.first(shapes.size() - count);
      return CoverageBounds(taken, surfaceFromClipPath);
    };

    std::optional<Box2d> box = KnownBounds(
        (shape.parentFromEntity * surfaceFromClipPath).transformBox(shape.path.bounds()));
    if (shape.groupPathCount != 0) {
      box = takeBounds(std::min(shape.groupPathCount, shapes.size()));
    }
    const auto ownClip = std::ranges::find_if(
        shapes.rbegin(), shapes.rend(),
        [&](const ClipPathShape& other) { return other.layer <= shape.layer; });
    const std::size_t ownClipCount = static_cast<std::size_t>(ownClip - shapes.rbegin());
    const Box2d limit =
        ownClipCount == 0 ? UnclippedBounds() : takeBounds(ownClipCount).value_or(Box2d());
    box = Overlap(box.value_or(Box2d()), limit);
    if (box.has_value()) {
      covered = Box2d::Union(covered.value_or(*box), *box);
    }
  }
  return covered;
}

/// Whether \p color at \p opacity is not transparent.
bool IsVisibleColor(const css::Color& color, const css::RGBA& currentColor, float opacity) {
  return color.resolve(currentColor, opacity).a != 0;
}

}  // namespace

bool CanLeaveMark(const components::PaintResolvedReference& paint, const css::RGBA& currentColor,
                  double opacity) {
  if (opacity <= 0.0) {
    return false;
  }
  const float narrowOpacity = NarrowToFloat(opacity);
  if (paint.fallback.has_value() && IsVisibleColor(*paint.fallback, currentColor, narrowOpacity)) {
    return true;
  }
  const auto* gradient =
      paint.reference.handle
          ? paint.reference.handle.try_get<components::ComputedGradientComponent>()
          : nullptr;
  return gradient == nullptr || std::ranges::any_of(gradient->stops, [&](const GradientStop& stop) {
           return IsVisibleColor(stop.color, currentColor, stop.opacity * narrowOpacity);
         });
}

bool CanLeaveMark(const components::ResolvedPaintServer& paint, const css::RGBA& currentColor,
                  double opacity) {
  if (const auto* solid = std::get_if<PaintServer::Solid>(&paint)) {
    return opacity > 0.0 && IsVisibleColor(solid->color, currentColor, NarrowToFloat(opacity));
  }
  const auto* reference = std::get_if<components::PaintResolvedReference>(&paint);
  return reference != nullptr && CanLeaveMark(*reference, currentColor, opacity);
}

bool FillCanLeaveMark(const PaintParams& paint) {
  return paint.drawFillComponent && CanLeaveMark(paint.fill, paint.currentColor, paint.fillOpacity);
}

bool StrokeCanLeaveMark(const PaintParams& paint, double strokeWidth) {
  return paint.drawStrokeComponent && !(strokeWidth <= 0.0) &&
         CanLeaveMark(paint.stroke, paint.currentColor, paint.strokeOpacity);
}

bool ShapeCanLeaveMark(const PaintParams& paint, double strokeWidth) {
  return FillCanLeaveMark(paint) || StrokeCanLeaveMark(paint, strokeWidth);
}

bool TextRunFillCanLeaveMark(const PaintParams& paint,
                             const components::ComputedTextComponent& text, std::size_t runIndex) {
  if (runIndex >= text.spans.size()) {
    return FillCanLeaveMark(paint);
  }
  const components::ComputedTextComponent::TextSpan& span = text.spans[runIndex];
  return span.ownsFill()
             ? CanLeaveMark(span.resolvedFill, paint.currentColor, span.fillOpacity * span.opacity)
             : span.opacity > 0.0 && FillCanLeaveMark(paint);
}

bool TextRunStrokeCanLeaveMark(const PaintParams& paint,
                               const components::ComputedTextComponent& text,
                               std::size_t runIndex) {
  if (runIndex >= text.spans.size()) {
    return CanLeaveMark(paint.stroke, paint.currentColor, paint.strokeOpacity);
  }
  const components::ComputedTextComponent::TextSpan& span = text.spans[runIndex];
  return CanLeaveMark(span.resolvedStroke, paint.currentColor, span.strokeOpacity * span.opacity);
}

namespace {

/// Whether \p span has the font size zero, so that nothing of it is drawn. A size that is not
/// resolved yet can be larger.
bool HasFontSizeZero(const components::ComputedTextComponent::TextSpan& span) {
  return span.hasResolvedFontSize && !span.fontSize.hasMathExpr() && span.fontSize.value <= 0.0;
}

}  // namespace

void RecordRefusedText(RendererInterface& renderer, bool layoutRefused,
                       const components::ComputedTextComponent& text,
                       entt::entity spanEffectOwner) {
  const auto canLeaveMark = [&](const components::ComputedTextComponent::TextSpan& span) {
    return span.end > span.start && !HasFontSizeZero(span) && !span.hidden &&
           span.visibility == Visibility::Visible && span.effectOwner == spanEffectOwner &&
           span.opacity > 0.0;
  };
  if (layoutRefused && std::ranges::any_of(text.spans, canLeaveMark)) {
    renderer.recordLostContent();
  }
}

bool TextElementFillIsUsed(const components::ComputedTextComponent& text, std::size_t runCount) {
  return runCount > text.spans.size() ||
         std::ranges::any_of(text.spans,
                             [](const components::ComputedTextComponent::TextSpan& span) {
                               return !span.ownsFill();
                             });
}

bool TextElementStrokeIsUsed(const components::ComputedTextComponent& text, std::size_t runCount) {
  return runCount > text.spans.size();
}

void PaintLossScope::end() {
  if (!canLeaveMark_) {
    budget_.refusals = refusalsBefore_;
    canLeaveMark_ = true;
  }
}

bool IsSingular(const Transform2d& transform) {
  constexpr double kTolerance = 1e-14;
  const Vector2d xAxis = Normalized(Vector2d(transform.data[0], transform.data[1]));
  const Vector2d yAxis = Normalized(Vector2d(transform.data[2], transform.data[3]));
  return std::abs(xAxis.x * yAxis.y - xAxis.y * yAxis.x) < kTolerance;
}

bool HasKnownPlace(const Box2d& surfaceBox) {
  return std::isfinite(surfaceBox.topLeft.x) && std::isfinite(surfaceBox.topLeft.y) &&
         std::isfinite(surfaceBox.bottomRight.x) && std::isfinite(surfaceBox.bottomRight.y);
}

bool CanReachSurface(const Box2d& box, const Transform2d& deviceFromBox,
                     const Vector2d& surfaceSize) {
  const Box2d deviceBox = deviceFromBox.transformBox(box);
  return !HasKnownPlace(deviceBox) ||
         (deviceBox.bottomRight.x > 0.0 && deviceBox.bottomRight.y > 0.0 &&
          deviceBox.topLeft.x < surfaceSize.x && deviceBox.topLeft.y < surfaceSize.y);
}

bool IsVisibleOnSurface(const Box2d& box, const Transform2d& deviceFromBox,
                        const Vector2d& surfaceSize) {
  const Box2d deviceBox = deviceFromBox.transformBox(box);
  if (!HasKnownPlace(deviceBox)) {
    return true;
  }
  const Vector2d topLeft(std::max(deviceBox.topLeft.x, 0.0), std::max(deviceBox.topLeft.y, 0.0));
  const Vector2d bottomRight(std::min(deviceBox.bottomRight.x, surfaceSize.x),
                             std::min(deviceBox.bottomRight.y, surfaceSize.y));
  return bottomRight.x > topLeft.x && bottomRight.y > topLeft.y &&
         HasVisibleArea(bottomRight - topLeft);
}

Box2d UnclippedBounds() {
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  return Box2d(Vector2d(-kInfinity, -kInfinity), Vector2d(kInfinity, kInfinity));
}

Box2d ClipBounds(const ResolvedClip& clip, const Transform2d& surfaceFromLocal) {
  Box2d bounds = UnclippedBounds();
  if (clip.clipRect.has_value()) {
    bounds = KnownBounds(surfaceFromLocal.transformBox(*clip.clipRect));
  }
  if (!clip.clipPaths.empty()) {
    const std::optional<Box2d> covered =
        CoverageBounds(clip.clipPaths, clip.clipPathUnitsTransform * surfaceFromLocal);
    bounds = Overlap(bounds, covered.value_or(Box2d())).value_or(Box2d());
  }
  return bounds;
}

bool PatternTileIsLost(const Box2d& tileRect, const Transform2d& deviceFromPattern) {
  return !(tileRect.width() <= 0.0) && !(tileRect.height() <= 0.0) &&
         !IsSingular(deviceFromPattern);
}

}  // namespace donner::svg
