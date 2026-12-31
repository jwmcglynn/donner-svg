/// @file
/// CompositorController rasterization and composition: dirty layer/segment
/// rasterization, segment/layer-set reconciliation, per-frame composition of
/// cached tiles and immediate spans, and composition for presentation.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/editor/TracyWrapper.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/filter/FilterSupport.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/compositor/CompositorControllerInternal.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/renderer/PixelFormatUtils.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/common/RenderingInstanceView.h"

namespace donner::svg::compositor {

namespace {

uint64_t SegmentTileId(Entity left, Entity right) {
  // INVARIANT: Fold entt::null to 0. Its all-ones value would set bit 63, which is reserved for the
  // ids of layer tiles.
  const auto normalize = [](Entity e) -> uint32_t {
    return (e == entt::null) ? 0u : static_cast<uint32_t>(entt::to_integral(e));
  };
  const uint64_t l = normalize(left);
  const uint64_t r = normalize(right);
  return (l << 32) | r;
}

/// Sets a layer payload from an offscreen drawn under @p raster, and records that raster with it.
/// Returns false and keeps the previous payload when the snapshot failed: a null texture snapshot,
/// which leaves the offscreen's drawn target attached, or an empty bitmap from a failed readback or
/// a refused target.
bool SetLayerPayloadFromOffscreen(CompositorLayer& layer, RendererInterface& offscreen,
                                  const Transform2d& surfaceFromEntity,
                                  const CompositorLayer::PayloadRaster& raster) {
  if (!offscreen.supportsTextureSnapshotCompositing()) {
    RendererBitmap bitmap = offscreen.takePremultipliedSnapshot();
    if (bitmap.empty()) {
      return false;
    }
    layer.setBitmap(std::move(bitmap), surfaceFromEntity, raster);
    return true;
  }
  std::shared_ptr<const RendererTextureSnapshot> texture = offscreen.takeTextureSnapshot();
  if (texture == nullptr) {
    return false;
  }
  layer.setTextureSnapshot(std::move(texture), surfaceFromEntity, raster);
  return true;
}

/// Sets a static-segment payload from a drawn offscreen. Returns false and keeps the previous
/// payload when the snapshot failed: a null texture snapshot, which leaves the offscreen's drawn
/// target attached, or an empty bitmap from a failed readback or a refused target.
bool SetSegmentPayloadFromOffscreen(RendererBitmap& segment,
                                    std::shared_ptr<const RendererTextureSnapshot>& segmentTexture,
                                    RendererInterface& offscreen) {
  if (!offscreen.supportsTextureSnapshotCompositing()) {
    RendererBitmap bitmap = offscreen.takePremultipliedSnapshot();
    if (bitmap.empty()) {
      return false;
    }
    segment = std::move(bitmap);
    segmentTexture.reset();
    return true;
  }
  std::shared_ptr<const RendererTextureSnapshot> texture = offscreen.takeTextureSnapshot();
  if (texture == nullptr) {
    return false;
  }
  segment = RendererBitmap{};
  segmentTexture = std::move(texture);
  return true;
}

/// True when a payload drawn under @p raster is still valid. A change of only the surface
/// translation keeps it valid, because the layer's compose offset carries the shift. A new canvas
/// size, scale, rotation or skew does not.
bool SameRasterUpToTranslation(const CompositorLayer::PayloadRaster& raster,
                               const Vector2i& canvasSize, const Transform2d& surfaceFromCanvas) {
  if (raster.canvasSize != canvasSize) {
    return false;
  }
  for (size_t i = 0; i < 4; ++i) {
    if (!NearEquals(raster.surfaceFromCanvas.data[i], surfaceFromCanvas.data[i])) {
      return false;
    }
  }
  return true;
}

/// Size of the payload that a compose step draws: the public bitmap when present, else the texture,
/// else zero.
Vector2i ComposePayloadDimensions(const RendererBitmap* bitmap,
                                  const std::shared_ptr<const RendererTextureSnapshot>& texture) {
  if (bitmap != nullptr && HasPublicTileBitmap(*bitmap)) {
    return bitmap->dimensions;
  }
  return texture != nullptr ? texture->dimensions() : Vector2i::Zero();
}

std::optional<std::uint64_t> CheckedRgbaSurfaceBytes(const Vector2i& dims) {
  if (dims.x <= 0 || dims.y <= 0) {
    return std::uint64_t{0};
  }
  const std::uint64_t w = static_cast<std::uint64_t>(dims.x);
  const std::uint64_t h = static_cast<std::uint64_t>(dims.y);
  if (w > std::numeric_limits<std::uint64_t>::max() / h ||
      w * h > std::numeric_limits<std::uint64_t>::max() / 4u) {
    return std::nullopt;
  }
  return w * h * 4u;
}

/// Returns whether the renderer's per-frame surface budget has enough remaining capacity for both
/// an offscreen tile of @p tileDims and the @p canvasSize main compose target in the same frame.
bool HasBudgetHeadroomForTileAndMainTarget(const RendererInterface& renderer,
                                           const Vector2i& tileDims, const Vector2i& canvasSize) {
  const RendererResourceStats stats = renderer.resourceStats();
  if (!stats.surfaceBudgetSupported || stats.surfaceLimitBytes == 0) {
    return true;
  }
  if (stats.surfaceBudgetRejected || stats.surfaceBytes > stats.surfaceLimitBytes) {
    return false;
  }
  const std::optional<std::uint64_t> tileBytes = CheckedRgbaSurfaceBytes(tileDims);
  const std::optional<std::uint64_t> mainTargetBytes = CheckedRgbaSurfaceBytes(canvasSize);
  if (!tileBytes.has_value() || !mainTargetBytes.has_value()) {
    return false;
  }
  const std::uint64_t remaining = stats.surfaceLimitBytes - stats.surfaceBytes;
  return *tileBytes <= remaining && *mainTargetBytes <= remaining - *tileBytes;
}

/// Returns whether a dirty offscreen tile should be drawn directly into the main compose target
/// while another slot is already presented directly, so that it cannot starve the main frame
/// target.
bool ShouldDirectDrawTileForMainTarget(const RendererInterface& renderer, const Vector2i& tileDims,
                                       const Vector2i& canvasSize, bool hasExpensiveEffect) {
  const RendererResourceStats stats = renderer.resourceStats();
  const bool budgeted = stats.surfaceBudgetSupported && stats.surfaceLimitBytes > 0;
  return (budgeted && hasExpensiveEffect) ||
         !HasBudgetHeadroomForTileAndMainTarget(renderer, tileDims, canvasSize);
}

/// Coverage threshold above which a span allocates the full canvas instead of a tight crop.
constexpr double kTightBoundsCoverageThreshold = 0.75;

std::optional<int> CheckedScaledDimension(double logicalSize, double devicePixelRatio) {
  if (!std::isfinite(logicalSize) || !std::isfinite(devicePixelRatio) || logicalSize <= 0.0 ||
      devicePixelRatio <= 0.0) {
    return std::nullopt;
  }
  const double scaled = std::ceil(logicalSize * devicePixelRatio);
  if (!std::isfinite(scaled) || scaled > static_cast<double>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }
  return static_cast<int>(scaled);
}

Vector2i BoundsOrCanvasDims(bool useTight, const Box2d& boundsCanvas,
                            const RenderViewport& viewport, const Vector2i& canvasSize) {
  if (!useTight) {
    return canvasSize;
  }
  const Vector2d size = boundsCanvas.size();
  const std::optional<int> width = CheckedScaledDimension(size.x, viewport.devicePixelRatio);
  const std::optional<int> height = CheckedScaledDimension(size.y, viewport.devicePixelRatio);
  if (!width.has_value() || !height.has_value()) {
    return canvasSize;
  }
  return Vector2i(*width, *height);
}

bool SpanUsesTightBounds(bool tightBoundedSegments,
                         const CompositorController::StaticSpanPlan& plan,
                         const RenderViewport& viewport) {
  if (!tightBoundedSegments || !plan.visible) {
    return false;
  }
  const double canvasArea = viewport.size.x * viewport.size.y;
  const double spanArea = plan.boundsCanvas.width() * plan.boundsCanvas.height();
  return std::isfinite(canvasArea) && std::isfinite(spanArea) && canvasArea > 0.0 &&
         spanArea < canvasArea * kTightBoundsCoverageThreshold;
}

struct DamagePatchRect {
  int left;
  int top;
  int right;
  int bottom;
};

std::optional<DamagePatchRect> ComputeDamagePatchRect(const Box2d& damageBoundsCanvas,
                                                      const Vector2d& ownerOffset,
                                                      const Vector2i& ownerSize) {
  constexpr double kDamageHaloPx = 3.0;
  const Vector2d localMin = damageBoundsCanvas.topLeft - ownerOffset;
  const Vector2d localMax = damageBoundsCanvas.bottomRight - ownerOffset;
  if (!std::isfinite(localMin.x) || !std::isfinite(localMin.y) || !std::isfinite(localMax.x) ||
      !std::isfinite(localMax.y)) {
    return std::nullopt;
  }
  const auto edge = [](double value, int maximum) {
    return static_cast<int>(std::clamp(value, 0.0, static_cast<double>(maximum)));
  };
  const DamagePatchRect rect{edge(std::floor(localMin.x - kDamageHaloPx), ownerSize.x),
                             edge(std::floor(localMin.y - kDamageHaloPx), ownerSize.y),
                             edge(std::ceil(localMax.x + kDamageHaloPx), ownerSize.x),
                             edge(std::ceil(localMax.y + kDamageHaloPx), ownerSize.y)};
  if (rect.left >= rect.right || rect.top >= rect.bottom ||
      static_cast<std::int64_t>(rect.right - rect.left) * (rect.bottom - rect.top) * 3 >=
          static_cast<std::int64_t>(ownerSize.x) * ownerSize.y) {
    return std::nullopt;
  }
  return rect;
}

bool DrawPreviousOutsideDamage(RendererInterface& offscreen,
                               const RendererTextureSnapshot& previous, const Vector2i& ownerSize,
                               const DamagePatchRect& rect) {
  const Box2d fullRect(Vector2d::Zero(), Vector2d(ownerSize.x, ownerSize.y));
  const auto copyOldOutside = [&](const Box2d& clipRect) {
    if (clipRect.width() <= 0.0 || clipRect.height() <= 0.0) {
      return true;
    }
    ResolvedClip clip;
    clip.clipRect = clipRect;
    offscreen.pushClip(clip);
    const bool drawn = offscreen.drawTextureSnapshot(previous, fullRect, 1.0, true);
    offscreen.popClip();
    return drawn;
  };
  bool composed = true;
  composed &= copyOldOutside(Box2d(Vector2d::Zero(), Vector2d(ownerSize.x, rect.top)));
  composed &= copyOldOutside(Box2d(Vector2d(0, rect.bottom), Vector2d(ownerSize.x, ownerSize.y)));
  composed &= copyOldOutside(Box2d(Vector2d(0, rect.top), Vector2d(rect.left, rect.bottom)));
  composed &=
      copyOldOutside(Box2d(Vector2d(rect.right, rect.top), Vector2d(ownerSize.x, rect.bottom)));
  return composed;
}

void ConfigureImmediatePresentation(ImmediateLayerPlan& plan, bool wasDynamicImmediate,
                                    bool directInteractionLayer, bool directFirstPolicy,
                                    bool textureCompositing) {
  const double estimatedRasterizeMs = EstimateStaticSpanRasterizeMs(
      plan.estimatedDrawOps, plan.estimatedPathVerbs, plan.estimatedUsesAreaCostlyPaint,
      static_cast<double>(plan.estimatedRetainedBytes) / 4.0, directFirstPolicy,
      textureCompositing);
  plan.estimatedRasterizeMs = estimatedRasterizeMs;
  plan.immediateBudgetMs = ImmediateStaticSpanBudgetMs();
  if ((directInteractionLayer || plan.staticHeuristicImmediate) &&
      IsImmediateSafe(plan.visible, plan.hasExpensiveEffect, plan.estimatedDrawOps)) {
    const double chargeMs = ImmediateStaticSpanBudgetChargeMs(estimatedRasterizeMs);
    plan.immediateBudgetChargeMs = chargeMs;
    if (plan.staticHeuristicImmediate) {
      plan.immediate = true;
    } else if (directInteractionLayer && estimatedRasterizeMs <= plan.immediateBudgetMs &&
               chargeMs <= plan.immediateBudgetMs) {
      plan.immediate = true;
      plan.dynamicHeuristicImmediate = true;
    }
  }
  if (wasDynamicImmediate && !plan.immediate && estimatedRasterizeMs > plan.immediateBudgetMs) {
    plan.demotedDynamicImmediate = true;
  }
}

bool CanPatchLayerPayload(const RendererInterface& renderer, const CompositorLayer& layer) {
  return renderer.supportsTextureSnapshotCompositing() && !layer.isImmediate() &&
         layer.textureSnapshot() != nullptr && layer.canvasFromBitmap().isIdentity();
}

bool CanPatchLayerGeometry(const CompositorLayer& layer, const LayerRasterGeometry& geometry,
                           const Vector2i& ownerSize) {
  return !geometry.interactionBoundsRejected && geometry.tight &&
         ownerSize == layer.textureSnapshot()->dimensions() &&
         geometry.canvasOffset == layer.canvasOffset() && ownerSize.x > 0 && ownerSize.y > 0;
}

/// True when pieces drawn for a masked owner can stand in for its tile, which needs the owner to
/// keep the tile's size and placement. Full-canvas and tight tiles both qualify.
bool OwnerTileGeometryUnchanged(const CompositorLayer& layer, const LayerRasterGeometry& geometry,
                                const Vector2i& ownerSize) {
  return !geometry.interactionBoundsRejected && ownerSize.x > 0 && ownerSize.y > 0 &&
         ownerSize == layer.textureSnapshot()->dimensions() &&
         geometry.canvasOffset == layer.canvasOffset();
}

/// True when @p instance renders content instantiated after its host entity, past the end of its
/// own range: a mask, markers, or pattern tiles, including a text span's own pattern tiles.
bool RendersAfterItself(const components::RenderingInstanceComponent& instance) {
  bool rendersContent = instance.mask.has_value() || instance.markerStart.has_value() ||
                        instance.markerMid.has_value() || instance.markerEnd.has_value();
  instance.forEachDrawnContent([&](const components::SubtreeInfo&) { rendersContent = true; });
  return rendersContent;
}

/// True when @p entity uses a non-normal mix-blend-mode or lacks computed style properties, so that
/// rasterizing it in an isolated piece against transparency would read the wrong backdrop.
bool HasNonNormalBlendMode(Registry& registry, Entity entity) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  if (instance == nullptr) {
    return false;
  }
  const auto* style = instance->styleHandle(registry).try_get<components::ComputedStyleComponent>();
  if (style == nullptr || !style->properties()) {
    return true;
  }
  return style->properties()->mixBlendMode.get().value() != MixBlendMode::Normal;
}

using EntityRun = std::pair<Entity, Entity>;

/// Runs of a masked owner's paint order before and after a target's subtree.
struct OwnerRunSplit {
  std::vector<EntityRun> below;
  std::vector<EntityRun> above;
};

/// Splits a masked owner's paint order around a target's subtree, one entity at a time. The owner
/// entity and its mask content are skipped: the per-frame mask pass replays them.
class OwnerRunSplitter {
public:
  OwnerRunSplitter(Registry& registry, Entity ownerEntity, EntityRun mask, EntityRun target)
      : registry_(registry), ownerEntity_(ownerEntity), mask_(mask), target_(target) {}

  /// Adds the next entity in paint order; false when the owner cannot be split around the target.
  bool add(Entity entity) {
    inMask_ = inMask_ || entity == mask_.first;
    // INVARIANT: Reject content past the mask's own range. The mask pass does not replay it, so the
    // runs would draw it as part of the owner.
    if (inMask_ && drawsContentOutsideMask(entity)) {
      return false;
    }
    const bool skipped = entity == ownerEntity_ || inMask_;
    if (entity == mask_.second) {
      inMask_ = false;
    }
    if (skipped) {
      closeRun();
      return !inTarget_;
    }
    if (entity == target_.first) {
      closeRun();
      inTarget_ = true;
    }
    if (inTarget_) {
      return addTargetEntity(entity);
    }
    if (targetComplete_ && HasNonNormalBlendMode(registry_, entity)) {
      return false;
    }
    extendRun(entity);
    return true;
  }

  /// The split, or nullopt when the target's subtree was not seen whole.
  std::optional<OwnerRunSplit> finish() {
    closeRun();
    if (!targetComplete_) {
      return std::nullopt;
    }
    return std::move(split_);
  }

private:
  /// Whether \p entity's own draw order lies within the mask's range.
  bool isInMaskRange(Entity entity) const {
    const auto* instance = registry_.try_get<components::RenderingInstanceComponent>(entity);
    return instance != nullptr &&
           instance->drawOrder >=
               registry_.get<components::RenderingInstanceComponent>(mask_.first).drawOrder &&
           instance->drawOrder <=
               registry_.get<components::RenderingInstanceComponent>(mask_.second).drawOrder;
  }

  bool drawsContentOutsideMask(Entity entity) const {
    bool outside = false;
    registry_.get<components::RenderingInstanceComponent>(entity).forEachDrawnContent(
        [&](const components::SubtreeInfo& content) {
          outside |= !isInMaskRange(content.firstRenderedEntity) ||
                     !isInMaskRange(content.lastRenderedEntity);
        });
    return outside;
  }

  bool addTargetEntity(Entity entity) {
    // INVARIANT: Reject a target that renders content after itself. That content is outside the
    // target's range, so the moved piece would leave it behind.
    const auto* instance = registry_.try_get<components::RenderingInstanceComponent>(entity);
    if (instance != nullptr && RendersAfterItself(*instance)) {
      return false;
    }
    if (HasNonNormalBlendMode(registry_, entity)) {
      return false;
    }
    if (entity == target_.second) {
      inTarget_ = false;
      targetComplete_ = true;
      runs_ = &split_.above;
    }
    return true;
  }

  void extendRun(Entity entity) {
    if (openRun_.has_value()) {
      openRun_->second = entity;
    } else {
      openRun_ = EntityRun{entity, entity};
    }
  }

  void closeRun() {
    if (openRun_.has_value()) {
      runs_->push_back(*openRun_);
      openRun_.reset();
    }
  }

  Registry& registry_;
  Entity ownerEntity_;
  EntityRun mask_;
  EntityRun target_;
  OwnerRunSplit split_;
  std::vector<EntityRun>* runs_ = &split_.below;
  std::optional<EntityRun> openRun_;
  bool inMask_ = false;
  bool inTarget_ = false;
  bool targetComplete_ = false;
};

/// Splits @p owner's paint order into runs before and after the @p target subtree's paint range, or
/// nullopt when the owner cannot be drawn in pieces around it.
std::optional<OwnerRunSplit> SplitOwnerAroundTarget(Registry& registry,
                                                    const CompositorLayer& owner,
                                                    EntityRun target) {
  const auto& ownerInstance = registry.get<components::RenderingInstanceComponent>(owner.entity());
  if (!ownerInstance.mask.has_value() || !ownerInstance.mask->subtreeInfo.has_value()) {
    return std::nullopt;
  }
  OwnerRunSplitter splitter(registry, owner.entity(),
                            EntityRun{ownerInstance.mask->subtreeInfo->firstRenderedEntity,
                                      ownerInstance.mask->subtreeInfo->lastRenderedEntity},
                            target);
  RenderingInstanceView view(registry);
  while (!view.done() && view.currentEntity() != owner.firstEntity()) {
    view.advance();
  }
  bool reachedLast = false;
  while (!view.done() && !reachedLast) {
    const Entity entity = view.currentEntity();
    reachedLast = entity == owner.lastEntity();
    view.advance();
    if (!splitter.add(entity)) {
      return std::nullopt;
    }
  }
  return splitter.finish();
}

/// True when the target's unclipped extent, with the antialiasing halo that the tile bounds carry,
/// fits @p ownerTileBounds. The target piece is clipped to the owner tile, so a drag could move
/// content into view that the piece does not hold.
bool TargetFitsOwnerTile(RendererInterface& renderer, Registry& registry, EntityRun target,
                         const RenderViewport& viewport, const Transform2d& surfaceFromCanvas,
                         const Box2d& ownerTileBounds) {
  RendererDriver boundsDriver(renderer);
  const std::optional<Box2d> targetBounds = boundsDriver.computeEntityRangeBounds(
      registry, target.first, target.second, viewport, surfaceFromCanvas,
      RendererDriver::EntityRangeBoundsOptions{.clipToCanvas = false, .allowMaskSuperset = true});
  if (!targetBounds.has_value()) {
    return false;
  }
  constexpr double kEdgePaddingPx = 2.0;
  return targetBounds->topLeft.x - kEdgePaddingPx >= ownerTileBounds.topLeft.x &&
         targetBounds->topLeft.y - kEdgePaddingPx >= ownerTileBounds.topLeft.y &&
         targetBounds->bottomRight.x + kEdgePaddingPx <= ownerTileBounds.bottomRight.x &&
         targetBounds->bottomRight.y + kEdgePaddingPx <= ownerTileBounds.bottomRight.y;
}

/// True when @p offsetPx is a whole number of pixels, so that a shifted draw copies texels exactly.
bool IsWholePixelOffset(const Vector2d& offsetPx) {
  return std::abs(offsetPx.x - std::round(offsetPx.x)) < 1e-9 &&
         std::abs(offsetPx.y - std::round(offsetPx.y)) < 1e-9;
}

/// Where a static span's tile lands on the canvas.
struct SpanTileBounds {
  /// The span's canvas bounds clipped to the canvas, snapped to whole pixels with an antialiasing
  /// halo; unset when the span cannot be bounded or has nothing on the canvas.
  std::optional<Box2d> snapped;
  /// Crop the tile to \ref snapped instead of allocating the whole canvas.
  bool useTight = false;
  /// The span is bounded and lies wholly outside the canvas.
  bool offCanvas = false;
};

SpanTileBounds ComputeSpanTileBounds(RendererInterface& renderer, Registry& registry, Entity first,
                                     Entity last, const RenderViewport& viewport,
                                     const Transform2d& surfaceFromCanvas) {
  RendererDriver boundsDriver(renderer);
  std::optional<Box2d> bounds =
      boundsDriver.computeEntityRangeBounds(registry, first, last, viewport, surfaceFromCanvas);
  if (!bounds.has_value()) {
    // INVARIANT: Query the unclipped bounds too. Clipped bounds are absent both for a span outside
    // the canvas and for a span that cannot be bounded, and only the first one may be skipped.
    bounds = boundsDriver.computeEntityRangeBounds(
        registry, first, last, viewport, surfaceFromCanvas,
        RendererDriver::EntityRangeBoundsOptions{.clipToCanvas = false});
  }
  const double canvasArea = viewport.size.x * viewport.size.y;
  SpanTileBounds result;
  if (!bounds.has_value() || canvasArea <= 0.0) {
    return result;
  }
  // INVARIANT: Bounds are geometric, not pixel aligned. Without the 1 px halo the crop cuts
  // antialiased edges off.
  constexpr double kEdgePaddingPx = 1.0;
  result.offCanvas = PaddedBoundsMissCanvas(*bounds, kEdgePaddingPx, viewport.size);
  const Vector2d padding(kEdgePaddingPx, kEdgePaddingPx);
  const Box2d padded(bounds->topLeft - padding, bounds->bottomRight + padding);
  const Vector2d snapTL(std::floor(std::max(0.0, padded.topLeft.x)),
                        std::floor(std::max(0.0, padded.topLeft.y)));
  const Vector2d snapBR(std::ceil(std::min(viewport.size.x, padded.bottomRight.x)),
                        std::ceil(std::min(viewport.size.y, padded.bottomRight.y)));
  if (snapBR.x <= snapTL.x || snapBR.y <= snapTL.y) {
    return result;
  }
  result.snapped = Box2d(snapTL, snapBR);
  result.useTight = result.snapped->width() * result.snapped->height() <
                    canvasArea * kTightBoundsCoverageThreshold;
  return result;
}

/// The entity's current absolute transform on the surface. A layer payload is stamped with it so
/// that a later pure translation can reuse the payload. An entity without a rendering instance was
/// promoted before the tree was prepared and counts as drawn at the origin.
Transform2d SurfaceFromLayerEntity(Registry& registry, Entity entity,
                                   const Transform2d& surfaceFromCanvas) {
  if (!registry.all_of<components::RenderingInstanceComponent>(entity)) {
    return Transform2d();
  }
  return registry.get<components::RenderingInstanceComponent>(entity).worldFromEntityTransform *
         surfaceFromCanvas;
}

}  // namespace

bool DrawsCopyOf(Registry& registry, Entity target) {
  for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
    if (shadow.lightEntity == target || IsDomDescendantOf(registry, shadow.lightEntity, target)) {
      return true;
    }
  }
  return components::AnyFilterImage(registry, [&](const RcString& href) {
    const Reference reference(href);
    if (reference.isExternal() || reference.fragment().empty()) {
      return false;
    }
    const Entity referenced =
        components::FindAttachedEntityByFragment(registry, reference.fragment());
    return referenced != entt::null &&
           (referenced == target || IsDomDescendantOf(registry, referenced, target) ||
            IsDomDescendantOf(registry, target, referenced));
  });
}

std::unique_ptr<RendererInterface> CompositorController::acquireOffscreen() {
  if (pooledOffscreen_ != nullptr) {
    ++lastRenderFrameStats_.offscreenRecycleCount;
    ++lastRenderFrameStats_.offscreenRecycleTotal;
    return std::move(pooledOffscreen_);
  }
  ++lastRenderFrameStats_.offscreenCreateCount;
  ++lastRenderFrameStats_.offscreenCreateTotal;
  return renderer().createOffscreenInstance();
}

void CompositorController::recycleOffscreen(std::unique_ptr<RendererInterface> offscreen) {
  pooledOffscreen_ = std::move(offscreen);
}

CompositorController::TileAttempt CompositorController::noteTileAttempt() {
  const RendererResourceStats stats = renderer().resourceStats();
  if (!bytesBeforeFirstTile_.has_value()) {
    bytesBeforeFirstTile_ = stats.surfaceBytes;
  }
  return TileAttempt{.startBytes = stats.surfaceBytes,
                     .budgetLatched = stats.surfaceBudgetRejected};
}

bool CompositorController::refusedTileCannotFitAlone(const TileAttempt& attempt,
                                                     const RendererInterface& offscreen) const {
  if (attempt.budgetLatched) {
    return false;
  }
  if (!tileAllocatedThisFrame_) {
    return true;
  }
  const RendererResourceStats stats = offscreen.resourceStats();
  const std::uint64_t reservedByTile =
      stats.surfaceBytes > attempt.startBytes ? stats.surfaceBytes - attempt.startBytes : 0;
  const std::uint64_t unavoidable = bytesBeforeFirstTile_.value_or(0);
  const std::uint64_t available =
      stats.surfaceLimitBytes > unavoidable ? stats.surfaceLimitBytes - unavoidable : 0;
  return stats.surfaceRefusedRequestBytes > available ||
         reservedByTile > available - stats.surfaceRefusedRequestBytes;
}

bool CompositorController::discardFailedOffscreen(std::unique_ptr<RendererInterface> offscreen) {
  const bool budgetRejected = offscreen->resourceStats().surfaceBudgetRejected;
  ++lastRenderFrameStats_.textureAllocationFailureCount;
  ++lastRenderFrameStats_.textureAllocationFailureTotal;
  if (budgetRejected) {
    surfaceBudgetExhaustedThisFrame_ = true;
  }
  return budgetRejected;
}

bool CompositorController::skipRasterizeUnderBudget(CompositorLayer& layer,
                                                    const ImmediateLayerPlan& previousPlan,
                                                    const Vector2i& canvasSize) {
  const bool presentedDirectly =
      previousPlan.budgetImmediate && previousPlan.budgetCanvasSize == canvasSize;
  if (!presentedDirectly && hasBudgetDirectSlot(canvasSize)) {
    const Vector2i layerDims = BoundsOrCanvasDims(previousPlan.visible, previousPlan.boundsCanvas,
                                                  lastViewport_, canvasSize);
    const bool hasExpensiveEffect =
        previousPlan.hasExpensiveEffect ||
        (layer.fallbackReasons() &
         (FallbackReason::BlendMode | FallbackReason::Filter | FallbackReason::ClipPath |
          FallbackReason::Mask | FallbackReason::Markers)) != FallbackReason::None;
    if (ShouldDirectDrawTileForMainTarget(renderer(), layerDims, canvasSize, hasExpensiveEffect)) {
      ImmediateLayerPlan plan = previousPlan;
      plan.immediate = true;
      layer.releasePayload();
      layer.setImmediatePlan(plan);
      layer.markDirty();
      layer.setLastRasterizeMs(0.0);
      return true;
    }
  }
  if (!presentedDirectly && !surfaceBudgetExhaustedThisFrame_) {
    return false;
  }
  if (!presentedDirectly && !(layer.isImmediate() && layer.hasRenderablePayload())) {
    // INVARIANT: Mark the layer dirty. It can be here only because the whole tree was dirty, which
    // no later frame repeats, so the layer would never be retried. A clean immediate layer keeps
    // its payload for the drag fast path.
    layer.markDirty();
  }
  layer.setLastRasterizeMs(0.0);
  return true;
}

void CompositorController::recordLayerAllocationFailure(
    CompositorLayer& layer, const ImmediateLayerPlan& previousPlan,
    const ImmediateLayerPlan& freshPlan, const Vector2i& canvasSize,
    std::unique_ptr<RendererInterface> offscreen, bool failedAlone) {
  if (!discardFailedOffscreen(std::move(offscreen)) || !failedAlone) {
    return;
  }
  ImmediateLayerPlan plan = previousPlan;
  plan.visible = freshPlan.visible;
  plan.boundsCanvas = freshPlan.boundsCanvas;
  plan.estimatedDrawOps = freshPlan.estimatedDrawOps;
  plan.estimatedPathVerbs = freshPlan.estimatedPathVerbs;
  plan.estimatedUsesAreaCostlyPaint = freshPlan.estimatedUsesAreaCostlyPaint;
  plan.hasExpensiveEffect = freshPlan.hasExpensiveEffect;
  plan.estimatedRetainedBytes = freshPlan.estimatedRetainedBytes;
  plan.estimatedRedrawCost = freshPlan.estimatedRedrawCost;
  plan.estimatedCacheOverheadCost = freshPlan.estimatedCacheOverheadCost;
  plan.staticHeuristicImmediate = freshPlan.staticHeuristicImmediate;
  plan.budgetImmediate = previousPlan.budgetRejected && previousPlan.budgetCanvasSize == canvasSize;
  plan.immediate = previousPlan.immediate || plan.budgetImmediate;
  plan.budgetRejected = true;
  plan.budgetCanvasSize = canvasSize;
  if (plan.budgetImmediate) {
    // INVARIANT: Release the payload. Nothing draws it, and it holds the memory that the budget ran
    // out of.
    layer.releasePayload();
  }
  layer.setImmediatePlan(plan);
}

bool CompositorController::adoptBudgetImmediateSpan(size_t slotIndex,
                                                    const StaticSpanPlan& previousPlan,
                                                    const StaticSpanPlan& freshPlan,
                                                    const Vector2i& canvasSize) {
  const bool struckDirect =
      previousPlan.budgetImmediate && previousPlan.budgetCanvasSize == canvasSize;
  const bool useTight = SpanUsesTightBounds(config_.tightBoundedSegments, freshPlan, lastViewport_);
  const Vector2i slotDims =
      BoundsOrCanvasDims(useTight, freshPlan.boundsCanvas, lastViewport_, canvasSize);
  const bool protectMainTarget = !struckDirect && hasBudgetDirectSlot(canvasSize) &&
                                 ShouldDirectDrawTileForMainTarget(renderer(), slotDims, canvasSize,
                                                                   freshPlan.hasExpensiveEffect);
  if (!struckDirect && !protectMainTarget) {
    return false;
  }
  StaticSpanPlan plan = struckDirect ? previousPlan : freshPlan;
  plan.slotIndex = slotIndex;
  plan.firstEntity = freshPlan.firstEntity;
  plan.lastEntity = freshPlan.lastEntity;
  plan.spanRangeLabel = freshPlan.spanRangeLabel;
  plan.budgetRejected = previousPlan.budgetRejected;
  plan.budgetImmediate = previousPlan.budgetImmediate;
  plan.budgetCanvasSize = previousPlan.budgetCanvasSize;
  plan.mode = StaticSpanMode::Immediate;
  if (protectMainTarget) {
    staticSegments_[slotIndex] = RendererBitmap{};
    staticSegmentTextures_[slotIndex].reset();
    staticSegmentStyleWorkIncomplete_[slotIndex] = false;
    staticSegmentOffsets_[slotIndex] = Vector2d::Zero();
  }
  staticSpanPlans_[slotIndex] = plan;
  staticSegmentDirty_[slotIndex] = protectMainTarget;
  return true;
}

void CompositorController::recordSegmentAllocationFailure(
    size_t slotIndex, const StaticSpanPlan& previousPlan, const StaticSpanPlan& freshPlan,
    const Vector2i& canvasSize, std::unique_ptr<RendererInterface> offscreen, bool failedAlone) {
  const bool budgetRejected = discardFailedOffscreen(std::move(offscreen));
  // INVARIANT: Record this frame's span range on every failure. A slot without a range counts as
  // empty, so the tile set would read as complete without this span.
  StaticSpanPlan plan = previousPlan;
  plan.slotIndex = slotIndex;
  plan.firstEntity = freshPlan.firstEntity;
  plan.lastEntity = freshPlan.lastEntity;
  plan.spanRangeLabel = freshPlan.spanRangeLabel;
  plan.visible = freshPlan.visible;
  plan.boundsCanvas = freshPlan.boundsCanvas;
  plan.estimatedDrawOps = freshPlan.estimatedDrawOps;
  plan.estimatedPathVerbs = freshPlan.estimatedPathVerbs;
  plan.estimatedUsesAreaCostlyPaint = freshPlan.estimatedUsesAreaCostlyPaint;
  plan.hasExpensiveEffect = freshPlan.hasExpensiveEffect;
  if (budgetRejected && failedAlone) {
    plan.budgetImmediate =
        previousPlan.budgetRejected && previousPlan.budgetCanvasSize == canvasSize;
    plan.budgetRejected = true;
    plan.budgetCanvasSize = canvasSize;
    if (plan.budgetImmediate) {
      plan.mode = StaticSpanMode::Immediate;
      // INVARIANT: Release the payload. Nothing draws it, and it holds the memory that the budget
      // ran out of.
      staticSegments_[slotIndex] = RendererBitmap{};
      staticSegmentTextures_[slotIndex].reset();
    }
  }
  staticSpanPlans_[slotIndex] = plan;
}

bool CompositorController::rasterizeSegmentSlot(
    size_t slotIndex, std::unique_ptr<RendererInterface> offscreen, Entity firstEntity,
    Entity lastEntity, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas,
    const StaticSpanPlan& previousPlan, const StaticSpanPlan& freshPlan,
    const Vector2i& canvasSize) {
  const TileAttempt attempt = noteTileAttempt();
  {
    RendererDriver driver(*offscreen, false, nullptr, styleWork_);
    if (!driver.drawEntityRangeInterruptibly(document().registry(), firstEntity, lastEntity,
                                             viewport, surfaceFromCanvas,
                                             [this]() { return isCancelled(); })) {
      return false;
    }
  }
  if (!SetSegmentPayloadFromOffscreen(staticSegments_[slotIndex], staticSegmentTextures_[slotIndex],
                                      *offscreen)) {
    const bool failedAlone = refusedTileCannotFitAlone(attempt, *offscreen);
    recordSegmentAllocationFailure(slotIndex, previousPlan, freshPlan, canvasSize,
                                   std::move(offscreen), failedAlone);
    return false;
  }
  tileAllocatedThisFrame_ = true;
  staticSegmentStyleWorkIncomplete_[slotIndex] = styleWork_->rejected();
  recycleOffscreen(std::move(offscreen));
  return true;
}

void CompositorController::yieldBetweenTiles() {
  if (config_.yieldBetweenTiles) {
    config_.yieldBetweenTiles();
  }
}

void CompositorController::rasterizeLayer(CompositorLayer& layer, const RenderViewport& viewport,
                                          const Transform2d& surfaceFromCanvas) {
  ZoneScopedN("Compositor::rasterizeLayer");
  const auto rasterizeStart = std::chrono::steady_clock::now();
  const ImmediateLayerPlan previousImmediatePlan = layer.immediatePlan();
  const bool wasDynamicImmediate = previousImmediatePlan.immediate &&
                                   previousImmediatePlan.dynamicHeuristicImmediate &&
                                   !previousImmediatePlan.staticHeuristicImmediate;
  const Vector2i canvasSize = BitmapDimensionsForViewport(viewport);
  if (skipRasterizeUnderBudget(layer, previousImmediatePlan, canvasSize)) {
    return;
  }

  Registry& registry = document().registry();
  const bool interactionLayer = activeHints_.contains(layer.entity());
  const LayerRasterGeometry geometry =
      ComputeLayerRasterGeometry(renderer(), registry, layer.firstEntity(), layer.lastEntity(),
                                 viewport, surfaceFromCanvas, interactionLayer);
  if (geometry.interactionBoundsRejected) {
    // INVARIANT: Never replace an oversized full-object tile with a viewport-clipped one, which
    // would show a cut object during the drag. The old complete presentation stays available.
    ++lastRenderFrameStats_.textureAllocationFailureCount;
    ++lastRenderFrameStats_.textureAllocationFailureTotal;
    surfaceBudgetExhaustedThisFrame_ = true;
    layer.markDirty();
    return;
  }
  if (geometry.offCanvas) {
    layer.setBitmap(
        TransparentPlaceholderBitmap(),
        SurfaceFromLayerEntity(registry, layer.entity(), surfaceFromCanvas),
        CompositorLayer::PayloadRaster{.canvasSize = canvasSize,
                                       .surfaceFromCanvas = surfaceFromCanvas,
                                       .clippedCanvasEdges = CompositorLayer::kClipEdgeAll});
    layer.setGeneration(nextTileGeneration_++);
    layer.setOpacity(1.0);
    layer.setCanvasOffset(Vector2d::Zero());
    layer.setLastRasterizeMs(0.0);
    layer.setImmediatePlan(ImmediateLayerPlan{});
    return;
  }
  ImmediateLayerPlan immediatePlan;
  immediatePlan.visible = geometry.boundsCanvas.has_value();
  if (geometry.boundsCanvas.has_value()) {
    immediatePlan.boundsCanvas = *geometry.boundsCanvas;
  }
  const StaticSpanCostEstimate cost =
      EstimateEntityRangeCost(registry, layer.firstEntity(), layer.lastEntity());
  const FallbackReason immediateBlockingFallbacks =
      layer.fallbackReasons() &
      (FallbackReason::BlendMode | FallbackReason::Filter | FallbackReason::ClipPath |
       FallbackReason::Mask | FallbackReason::Markers);
  immediatePlan.estimatedDrawOps = cost.drawOps;
  immediatePlan.estimatedPathVerbs = cost.pathVerbs;
  immediatePlan.estimatedUsesAreaCostlyPaint = cost.usesAreaCostlyPaint;
  immediatePlan.hasExpensiveEffect =
      cost.hasExpensiveEffect || immediateBlockingFallbacks != FallbackReason::None;
  if (immediatePlan.visible) {
    const bool directFirstPolicy = config_.promotionPolicy == PromotionPolicy::DirectFirst;
    const bool textureCompositing = renderer().supportsTextureSnapshotCompositing();
    const StaticSpanPresentationCost presentationCost = EstimateStaticSpanPresentationCost(
        cost, immediatePlan.boundsCanvas, directFirstPolicy, textureCompositing);
    immediatePlan.estimatedRetainedBytes = presentationCost.retainedBytes;
    immediatePlan.estimatedRedrawCost = presentationCost.redrawCost;
    immediatePlan.estimatedCacheOverheadCost = presentationCost.cacheOverheadCost;
    immediatePlan.staticHeuristicImmediate =
        IsImmediateSafe(immediatePlan.visible, immediatePlan.hasExpensiveEffect,
                        immediatePlan.estimatedDrawOps) &&
        (IsCheapDirectGeometry(cost) ||
         presentationCost.redrawCost <= presentationCost.cacheOverheadCost);
  }

  const TileAttempt attempt = noteTileAttempt();
  auto offscreen = acquireOffscreen();
  UTILS_RELEASE_ASSERT(offscreen != nullptr);

  double deferredOpacity = 1.0;
  {
    ZoneScopedN("Compositor::rasterizeLayer::drawEntityRange");
    RendererDriver driver(*offscreen, false, nullptr, styleWork_);
    driver.setDeferredRootOpacityEntity(layer.entity());
    if (!driver.drawEntityRangeInterruptibly(registry, layer.firstEntity(), layer.lastEntity(),
                                             geometry.viewport, geometry.surfaceFromCanvas,
                                             [this]() { return isCancelled(); })) {
      return;
    }
    deferredOpacity = driver.deferredRootOpacity();
  }

  const Transform2d surfaceFromEntity =
      SurfaceFromLayerEntity(registry, layer.entity(), surfaceFromCanvas);
  const CompositorLayer::PayloadRaster payloadRaster{
      .canvasSize = canvasSize,
      .surfaceFromCanvas = surfaceFromCanvas,
      .styleWorkIncomplete = styleWork_->rejected(),
      .clippedCanvasEdges = geometry.clippedCanvasEdges,
  };
  if (!SetLayerPayloadFromOffscreen(layer, *offscreen, surfaceFromEntity, payloadRaster)) {
    const bool failedAlone = refusedTileCannotFitAlone(attempt, *offscreen);
    recordLayerAllocationFailure(layer, previousImmediatePlan, immediatePlan, canvasSize,
                                 std::move(offscreen), failedAlone);
    layer.markDirty();
    return;
  }
  tileAllocatedThisFrame_ = true;
  // INVARIANT: Recycle the offscreen only after the snapshot detached its target. The cancelled
  // paths above return without it, so a half-drawn offscreen never reaches the pool.
  recycleOffscreen(std::move(offscreen));
  // INVARIANT: Stamp the controller's generation. The payload setters count from 1 for each new
  // layer, so after a document replace the count can match a cached tile of the old document at the
  // same entity id, and the new pixels would never upload.
  layer.setGeneration(nextTileGeneration_++);
  layer.setOpacity(deferredOpacity);
  layer.setCanvasOffset(geometry.canvasOffset);
  const auto rasterizeEnd = std::chrono::steady_clock::now();
  const auto elapsedUs =
      std::chrono::duration_cast<std::chrono::microseconds>(rasterizeEnd - rasterizeStart).count();
  const double elapsedMs = static_cast<double>(elapsedUs) / 1000.0;
  layer.setLastRasterizeMs(elapsedMs);
  immediatePlan.measuredRasterizeMs = elapsedMs;
  // INVARIANT: Decide from the geometry estimate, never from the measured time, or the presentation
  // depends on the machine's load.
  ConfigureImmediatePresentation(immediatePlan, wasDynamicImmediate,
                                 interactionLayer || layer.entity() == splitStaticLayersEntity_,
                                 config_.promotionPolicy == PromotionPolicy::DirectFirst,
                                 renderer().supportsTextureSnapshotCompositing());
  layer.setImmediatePlan(immediatePlan);
  yieldBetweenTiles();
}

bool CompositorController::rasterizeLayerDamage(CompositorLayer& layer,
                                                const RenderViewport& viewport,
                                                const Transform2d& surfaceFromCanvas,
                                                const Box2d& damageBoundsCanvas) {
  if (!CanPatchLayerPayload(renderer(), layer)) {
    return false;
  }
  Registry& registry = document().registry();
  const LayerRasterGeometry geometry = ComputeLayerRasterGeometry(
      renderer(), registry, layer.firstEntity(), layer.lastEntity(), viewport, surfaceFromCanvas);
  const Vector2i ownerSize = BitmapDimensionsForViewport(geometry.viewport);
  if (!CanPatchLayerGeometry(layer, geometry, ownerSize)) {
    return false;
  }

  const std::optional<DamagePatchRect> rect =
      ComputeDamagePatchRect(damageBoundsCanvas, layer.canvasOffset(), ownerSize);
  if (!rect.has_value()) {
    return false;
  }

  const auto started = std::chrono::steady_clock::now();
  const std::shared_ptr<const RendererTextureSnapshot> previous = layer.textureSnapshot();
  std::unique_ptr<RendererInterface> offscreen = acquireOffscreen();
  UTILS_RELEASE_ASSERT(offscreen != nullptr);
  offscreen->beginFrame(geometry.viewport);
  offscreen->setPaint(PaintParams{});
  offscreen->setTransform(Transform2d());
  const bool previousComposed = DrawPreviousOutsideDamage(*offscreen, *previous, ownerSize, *rect);

  const Box2d patchRect(Vector2d(rect->left, rect->top), Vector2d(rect->right, rect->bottom));
  ResolvedClip patchClip;
  patchClip.clipRect = patchRect;
  offscreen->pushClip(patchClip);
  RendererDriver patchDriver(*offscreen, false, nullptr, styleWork_);
  patchDriver.setConservativeEarlyLeafCulling(true);
  patchDriver.setDamageMaskElisionEnabled(true);
  patchDriver.setDeferredRootOpacityEntity(layer.entity());
  const RendererResourceStats beforePatchStats = offscreen->resourceStats();
  const auto shouldCancelPatch = [this, &offscreen, &beforePatchStats]() {
    if (config_.damageCancellationHookForTesting) {
      const std::size_t currentDraws = offscreen->resourceStats().geometryDraws;
      config_.damageCancellationHookForTesting(
          currentDraws - std::min(currentDraws, beforePatchStats.geometryDraws));
    }
    return isCancelled();
  };
  const bool patchRendered = patchDriver.drawEntityRangeIntoCurrentFrameInterruptibly(
      registry, layer.firstEntity(), layer.lastEntity(), geometry.viewport,
      geometry.surfaceFromCanvas, patchRect, shouldCancelPatch);
  const double deferredOpacity = patchDriver.deferredRootOpacity();
  const RendererResourceStats patchStats = offscreen->resourceStats();
  offscreen->popClip();
  offscreen->endFrame();
  if (!patchRendered) {
    return false;
  }
  if (!previousComposed) {
    discardFailedOffscreen(std::move(offscreen));
    return false;
  }

  Transform2d surfaceFromEntity;
  if (registry.all_of<components::RenderingInstanceComponent>(layer.entity())) {
    surfaceFromEntity = registry.get<components::RenderingInstanceComponent>(layer.entity())
                            .worldFromEntityTransform *
                        surfaceFromCanvas;
  }
  const CompositorLayer::PayloadRaster raster{
      .canvasSize = BitmapDimensionsForViewport(viewport),
      .surfaceFromCanvas = surfaceFromCanvas,
      .styleWorkIncomplete = styleWork_->rejected() || layer.styleWorkIncomplete(),
      .clippedCanvasEdges = geometry.clippedCanvasEdges,
  };
  if (!SetLayerPayloadFromOffscreen(layer, *offscreen, surfaceFromEntity, raster)) {
    discardFailedOffscreen(std::move(offscreen));
    return false;
  }
  tileAllocatedThisFrame_ = true;
  layer.setGeneration(nextTileGeneration_++);
  layer.setOpacity(deferredOpacity);
  layer.setCanvasOffset(geometry.canvasOffset);
  layer.setLastRasterizeMs(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
          .count());
  ++lastRenderFrameStats_.damagePatchTileCount;
  lastRenderFrameStats_.damagePatchGeometryDraws +=
      patchStats.geometryDraws >= beforePatchStats.geometryDraws
          ? patchStats.geometryDraws - beforePatchStats.geometryDraws
          : patchStats.geometryDraws;
  recycleOffscreen(std::move(offscreen));
  yieldBetweenTiles();
  return true;
}

bool CompositorController::buildMaskedChildDragPieces(CompositorLayer& owner, Entity target,
                                                      const RenderViewport& viewport,
                                                      const Transform2d& surfaceFromCanvas) {
  maskedChildDragPieces_.reset();
  if (!CanPatchLayerPayload(renderer(), owner)) {
    return false;
  }
  Registry& registry = document().registry();
  const LayerRasterGeometry geometry = ComputeLayerRasterGeometry(
      renderer(), registry, owner.firstEntity(), owner.lastEntity(), viewport, surfaceFromCanvas);
  const Vector2i ownerSize = BitmapDimensionsForViewport(geometry.viewport);
  if (!OwnerTileGeometryUnchanged(owner, geometry, ownerSize) || DrawsCopyOf(registry, target)) {
    return false;
  }
  const EntityRun targetRange = computeEntityRange(registry, target);
  const std::optional<OwnerRunSplit> split = SplitOwnerAroundTarget(registry, owner, targetRange);
  const Box2d ownerTileBounds(geometry.canvasOffset,
                              geometry.canvasOffset + Vector2d(ownerSize.x, ownerSize.y));
  if (!split.has_value() || !TargetFitsOwnerTile(renderer(), registry, targetRange, viewport,
                                                 surfaceFromCanvas, ownerTileBounds)) {
    return false;
  }

  std::optional<std::shared_ptr<const RendererTextureSnapshot>> below = drawMaskedChildDragPiece(
      registry, split->below, geometry.viewport, geometry.surfaceFromCanvas);
  if (!below.has_value()) {
    return false;
  }
  const std::array<EntityRun, 1> targetRuns{targetRange};
  std::optional<std::shared_ptr<const RendererTextureSnapshot>> targetPiece =
      drawMaskedChildDragPiece(registry, targetRuns, geometry.viewport, geometry.surfaceFromCanvas);
  if (!targetPiece.has_value() || *targetPiece == nullptr) {
    return false;
  }
  std::optional<std::shared_ptr<const RendererTextureSnapshot>> above = drawMaskedChildDragPiece(
      registry, split->above, geometry.viewport, geometry.surfaceFromCanvas);
  if (!above.has_value()) {
    return false;
  }

  maskedChildDragPieces_ = MaskedChildDragPieces{
      .owner = owner.entity(),
      .target = target,
      .below = std::move(*below),
      .targetPiece = std::move(*targetPiece),
      .above = std::move(*above),
      .ownerBitmapFromCanvas = geometry.surfaceFromCanvas,
      .ownerBitmapFromTargetAtStamp =
          registry.get<components::RenderingInstanceComponent>(target).worldFromEntityTransform *
          geometry.surfaceFromCanvas,
      .ownerSize = ownerSize,
      .canvasSize = BitmapDimensionsForViewport(viewport),
      .surfaceFromCanvas = surfaceFromCanvas,
      .ownerGeneration = owner.generation(),
      .styleWorkIncomplete = styleWork_->rejected(),
  };
  return true;
}

std::optional<std::shared_ptr<const RendererTextureSnapshot>>
CompositorController::drawMaskedChildDragPiece(Registry& registry,
                                               std::span<const std::pair<Entity, Entity>> runs,
                                               const RenderViewport& tileViewport,
                                               const Transform2d& tileSurfaceFromCanvas) {
  if (isCancelled()) {
    return std::nullopt;
  }
  if (runs.empty()) {
    return std::shared_ptr<const RendererTextureSnapshot>();
  }
  std::unique_ptr<RendererInterface> offscreen = acquireOffscreen();
  UTILS_RELEASE_ASSERT(offscreen != nullptr);
  offscreen->beginFrame(tileViewport);
  RendererDriver driver(*offscreen, false, nullptr, styleWork_);
  for (const auto& [first, last] : runs) {
    driver.drawEntityRangeIntoCurrentFrame(registry, first, last, tileViewport,
                                           tileSurfaceFromCanvas);
  }
  offscreen->endFrame();
  if (isCancelled()) {
    return std::nullopt;
  }
  std::shared_ptr<const RendererTextureSnapshot> texture = offscreen->takeTextureSnapshot();
  if (texture == nullptr) {
    discardFailedOffscreen(std::move(offscreen));
    return std::nullopt;
  }
  tileAllocatedThisFrame_ = true;
  recycleOffscreen(std::move(offscreen));
  yieldBetweenTiles();
  if (isCancelled()) {
    return std::nullopt;
  }
  return texture;
}

bool CompositorController::drawShiftedMaskedChildDragPieces(RendererInterface& renderer,
                                                            const MaskedChildDragPieces& pieces,
                                                            const Vector2d& targetOffsetPx) {
  renderer.setPaint(PaintParams{});
  const Box2d ownerRect(Vector2d::Zero(), Vector2d(pieces.ownerSize.x, pieces.ownerSize.y));
  const Box2d targetRect(ownerRect.topLeft + targetOffsetPx,
                         ownerRect.bottomRight + targetOffsetPx);
  bool composed = true;
  if (pieces.below != nullptr) {
    composed &= renderer.drawTextureSnapshot(*pieces.below, ownerRect, 1.0, true);
  }
  composed &= renderer.drawTextureSnapshot(*pieces.targetPiece, targetRect, 1.0,
                                           IsWholePixelOffset(targetOffsetPx));
  if (pieces.above != nullptr) {
    composed &= renderer.drawTextureSnapshot(*pieces.above, ownerRect, 1.0, true);
  }
  return composed;
}

bool CompositorController::composeMaskedOwnerFromPieces(CompositorLayer& owner,
                                                        const Vector2d& targetOffsetPx,
                                                        const RenderViewport& viewport,
                                                        const Transform2d& surfaceFromCanvas) {
  if (!maskedChildDragPieces_.has_value() || maskedChildDragPieces_->owner != owner.entity() ||
      !CanPatchLayerPayload(renderer(), owner)) {
    return false;
  }
  MaskedChildDragPieces& pieces = *maskedChildDragPieces_;
  Registry& registry = document().registry();
  // INVARIANT: Compute the geometry again. A moved child that changes the owner's tile needs the
  // full raster.
  const LayerRasterGeometry geometry = ComputeLayerRasterGeometry(
      renderer(), registry, owner.firstEntity(), owner.lastEntity(), viewport, surfaceFromCanvas);
  if (BitmapDimensionsForViewport(geometry.viewport) != pieces.ownerSize ||
      !OwnerTileGeometryUnchanged(owner, geometry, pieces.ownerSize)) {
    return false;
  }

  const auto started = std::chrono::steady_clock::now();
  std::unique_ptr<RendererInterface> offscreen = acquireOffscreen();
  UTILS_RELEASE_ASSERT(offscreen != nullptr);
  offscreen->beginFrame(geometry.viewport);
  RendererDriver driver(*offscreen, false, nullptr, styleWork_);
  const bool drawn = driver.drawUnderEntityMaskIntoCurrentFrame(
      registry, owner.entity(), geometry.viewport, geometry.surfaceFromCanvas,
      [&] { return drawShiftedMaskedChildDragPieces(*offscreen, pieces, targetOffsetPx); });
  offscreen->endFrame();
  if (!drawn) {
    discardFailedOffscreen(std::move(offscreen));
    return false;
  }

  Transform2d surfaceFromEntity;
  if (registry.all_of<components::RenderingInstanceComponent>(owner.entity())) {
    surfaceFromEntity = registry.get<components::RenderingInstanceComponent>(owner.entity())
                            .worldFromEntityTransform *
                        surfaceFromCanvas;
  }
  const CompositorLayer::PayloadRaster raster{
      .canvasSize = BitmapDimensionsForViewport(viewport),
      .surfaceFromCanvas = surfaceFromCanvas,
      .styleWorkIncomplete = styleWork_->rejected() || pieces.styleWorkIncomplete,
      .clippedCanvasEdges = geometry.clippedCanvasEdges,
  };
  if (!SetLayerPayloadFromOffscreen(owner, *offscreen, surfaceFromEntity, raster)) {
    discardFailedOffscreen(std::move(offscreen));
    return false;
  }
  tileAllocatedThisFrame_ = true;
  owner.setGeneration(nextTileGeneration_++);
  owner.setOpacity(1.0);
  owner.setCanvasOffset(geometry.canvasOffset);
  owner.setLastRasterizeMs(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
          .count());
  pieces.ownerGeneration = owner.generation();
  pieces.composed = true;
  ++lastRenderFrameStats_.maskedChildComposeTileCount;
  recycleOffscreen(std::move(offscreen));
  yieldBetweenTiles();
  return true;
}

namespace {

/// A promoted layer's first and last index in paint order. Both equal the paint order's size when
/// the layer's entities are not in it.
struct LayerPaintRange {
  size_t firstIdx = 0;  ///< Index of the layer's first entity.
  size_t lastIdx = 0;   ///< Index of the last entity that belongs to the layer.
};

/// Extends @p lastIdx over the mask, marker and pattern content drawn for the entities in
/// `[firstIdx, lastIdx]`. That content is instantiated after the element that draws it, so it can
/// follow the layer's last entity in paint order. It belongs to the layer: the next segment must
/// start after it, or it would draw that content as ordinary content.
size_t LastIndexWithDrawnContent(Registry& registry, const std::vector<Entity>& paintOrder,
                                 size_t firstIdx, size_t lastIdx) {
  int coveredDrawOrder =
      registry.get<components::RenderingInstanceComponent>(paintOrder[lastIdx]).drawOrder;
  for (size_t j = firstIdx; j < paintOrder.size(); ++j) {
    const auto& instance = registry.get<components::RenderingInstanceComponent>(paintOrder[j]);
    if (j > lastIdx && instance.drawOrder > coveredDrawOrder) {
      break;
    }
    coveredDrawOrder =
        std::max(coveredDrawOrder, RendererDriver::LastDrawOrderOfDrawnContent(registry, instance));
    lastIdx = std::max(lastIdx, j);
  }
  return lastIdx;
}

/// Finds the paint-order indices of a layer whose entity range is `[first, last]`, with the
/// content drawn for its elements included.
LayerPaintRange FindLayerPaintRange(Registry& registry, const std::vector<Entity>& paintOrder,
                                    Entity first, Entity last) {
  size_t firstIdx = paintOrder.size();
  size_t lastIdx = paintOrder.size();
  for (size_t j = 0; j < paintOrder.size(); ++j) {
    if (paintOrder[j] == first) {
      firstIdx = j;
    }
    if (paintOrder[j] == last) {
      lastIdx = j;
      break;
    }
  }
  if (firstIdx < paintOrder.size()) {
    if (lastIdx >= paintOrder.size()) {
      lastIdx = firstIdx;
    }
    lastIdx = LastIndexWithDrawnContent(registry, paintOrder, firstIdx, lastIdx);
  }
  return {firstIdx, lastIdx};
}

/// Computes `[startIdx, endIdx]` paint-order slices for each static segment around `layerRanges`.
/// Layers absent from `paintOrder` (`firstIdx >= paintOrderSize`) yield an empty preceding slot
/// without advancing the cursor, keeping multi-layer segment slices monotonic and disjoint.
std::vector<std::pair<size_t, size_t>> ComputeStaticSegmentPaintRanges(
    size_t paintOrderSize, std::span<const LayerPaintRange> layerRanges) {
  constexpr std::pair<size_t, size_t> kEmptyRange{1u, 0u};
  std::vector<std::pair<size_t, size_t>> ranges(layerRanges.size() + 1u, kEmptyRange);
  size_t cursor = 0;
  for (size_t i = 0; i < layerRanges.size(); ++i) {
    if (layerRanges[i].firstIdx >= paintOrderSize) {
      continue;
    }
    if (cursor < layerRanges[i].firstIdx) {
      ranges[i] = {cursor, layerRanges[i].firstIdx - 1u};
    }
    cursor = std::max(cursor, layerRanges[i].lastIdx + 1u);
  }
  if (paintOrderSize > 0u && cursor < paintOrderSize) {
    ranges[layerRanges.size()] = {cursor, paintOrderSize - 1u};
  }
  return ranges;
}

void PopulateSpanPresentationCost(CompositorController::StaticSpanPlan& spanPlan,
                                  const StaticSpanCostEstimate& cost,
                                  const Box2d& tightBoundsSnapped, bool immediateStaticSpans,
                                  bool directFirstPolicy, bool textureCompositing) {
  spanPlan.boundsCanvas = tightBoundsSnapped;
  const StaticSpanPresentationCost presentationCost = EstimateStaticSpanPresentationCost(
      cost, tightBoundsSnapped, directFirstPolicy, textureCompositing);
  spanPlan.estimatedRetainedBytes = presentationCost.retainedBytes;
  spanPlan.estimatedRedrawCost = presentationCost.redrawCost;
  spanPlan.estimatedCacheOverheadCost = presentationCost.cacheOverheadCost;
  spanPlan.staticHeuristicImmediate =
      immediateStaticSpans && IsStaticSpanImmediateSafe(spanPlan) &&
      presentationCost.redrawCost <= presentationCost.cacheOverheadCost;
}

}  // namespace

void CompositorController::holdEmptySegment(size_t slotIndex) {
  staticSegments_[slotIndex] = TransparentPlaceholderBitmap();
  staticSegmentStyleWorkIncomplete_[slotIndex] = false;
  staticSegmentTextures_[slotIndex].reset();
  staticSegmentOffsets_[slotIndex] = Vector2d::Zero();
}

void CompositorController::rasterizeDirtyStaticSegments(const RenderViewport& viewport,
                                                        const Transform2d& surfaceFromCanvas) {
  ZoneScopedN("Compositor::rasterizeDirtyStaticSegmentsImpl");
  const size_t layerCount = layers_.size();
  UTILS_RELEASE_ASSERT(staticSegments_.size() == layerCount + 1);
  UTILS_RELEASE_ASSERT(staticSegmentDirty_.size() == layerCount + 1);

  // INVARIANT: Size every per-segment vector to the slots. The cache resets clear them, and the
  // writes below would go out of bounds.
  if (staticSegmentOffsets_.size() != layerCount + 1) {
    staticSegmentOffsets_.resize(layerCount + 1, Vector2d::Zero());
  }
  staticSegmentStyleWorkIncomplete_.resize(layerCount + 1, false);
  if (staticSegmentTextures_.size() != layerCount + 1) {
    staticSegmentTextures_.resize(layerCount + 1);
  }
  if (staticSegmentLastRasterizeMs_.size() != layerCount + 1) {
    staticSegmentLastRasterizeMs_.resize(layerCount + 1, 0.0);
  }
  if (staticSpanPlans_.size() != layerCount + 1) {
    staticSpanPlans_.resize(layerCount + 1);
  }

  if (std::none_of(staticSegmentDirty_.begin(), staticSegmentDirty_.end(),
                   [](bool dirty) { return dirty; })) {
    return;
  }

  Registry& registry = document().registry();

  std::vector<Entity> paintOrder;
  {
    ZoneScopedN("Compositor::paintOrderSnapshot");
    ++fastPathCounters_.paintOrderSnapshots;
    const auto& storage = registry.storage<components::RenderingInstanceComponent>();
    paintOrder.reserve(storage.size());
    RenderingInstanceView view(registry);
    while (!view.done()) {
      paintOrder.push_back(view.currentEntity());
      view.advance();
    }
  }

  std::vector<LayerPaintRange> layerRanges(layerCount);
  for (size_t i = 0; i < layerCount; ++i) {
    layerRanges[i] = FindLayerPaintRange(registry, paintOrder, layers_[i].firstEntity(),
                                         layers_[i].lastEntity());
  }
  const std::vector<std::pair<size_t, size_t>> segmentRanges =
      ComputeStaticSegmentPaintRanges(paintOrder.size(), layerRanges);

  double immediateBudgetUsedMs = 0.0;
  for (size_t i = 0; i <= layerCount; ++i) {
    if (!staticSegmentDirty_[i]) {
      continue;
    }
    // INVARIANT: Keep the dirty flags of the slots not reached, so that the next frame resumes
    // them.
    if (isCancelled()) {
      return;
    }
    ZoneScopedN("Compositor::rasterizeSegment");
    const auto segmentRasterizeStart = std::chrono::steady_clock::now();

    RendererBitmap previousSegmentBitmap = staticSegments_[i];
    const std::shared_ptr<const RendererTextureSnapshot> previousSegmentTexture =
        staticSegmentTextures_[i];
    const Vector2d previousSegmentOffset = staticSegmentOffsets_[i];

    const auto [startIdx, endIdx] = segmentRanges[i];
    const bool segmentIsEmpty =
        paintOrder.empty() || startIdx > endIdx || startIdx >= paintOrder.size();

    StaticSpanPlan spanPlan;
    spanPlan.slotIndex = i;
    const StaticSpanPlan previousSpanPlan =
        i < staticSpanPlans_.size() ? staticSpanPlans_[i] : StaticSpanPlan{};
    const bool wasImmediate = previousSpanPlan.mode == StaticSpanMode::Immediate;
    const bool wasDynamicImmediate = wasImmediate && previousSpanPlan.dynamicHeuristicImmediate &&
                                     !previousSpanPlan.staticHeuristicImmediate;
    if (!segmentIsEmpty) {
      spanPlan.firstEntity = paintOrder[startIdx];
      spanPlan.lastEntity = paintOrder[endIdx];
      spanPlan.spanRangeLabel = SpanRangeLabel(registry, spanPlan.firstEntity, spanPlan.lastEntity);
    }

    if (segmentIsEmpty) {
      ZoneScopedN("Compositor::segment::emptyBitmap");
      holdEmptySegment(i);
    } else {
      SpanTileBounds tileBounds;
      if (config_.tightBoundedSegments) {
        ZoneScopedN("Compositor::segment::computeBounds");
        tileBounds = ComputeSpanTileBounds(renderer(), registry, paintOrder[startIdx],
                                           paintOrder[endIdx], viewport, surfaceFromCanvas);
      }
      const bool visibleInViewport = tileBounds.snapped.has_value();
      const bool offCanvas = tileBounds.offCanvas;
      const bool useTight = tileBounds.useTight;
      const Box2d tightBoundsSnapped = tileBounds.snapped.value_or(Box2d());

      const StaticSpanCostEstimate cost =
          EstimateStaticSpanCost(registry, paintOrder, startIdx, endIdx);
      spanPlan.estimatedDrawOps = cost.drawOps;
      spanPlan.estimatedPathVerbs = cost.pathVerbs;
      spanPlan.estimatedUsesAreaCostlyPaint = cost.usesAreaCostlyPaint;
      spanPlan.hasExpensiveEffect = cost.hasExpensiveEffect;
      spanPlan.visible = visibleInViewport;
      if (visibleInViewport) {
        PopulateSpanPresentationCost(spanPlan, cost, tightBoundsSnapped,
                                     config_.immediateStaticSpans,
                                     config_.promotionPolicy == PromotionPolicy::DirectFirst,
                                     renderer().supportsTextureSnapshotCompositing());
      }

      const Vector2i canvasSize = BitmapDimensionsForViewport(viewport);
      if (!offCanvas && adoptBudgetImmediateSpan(i, previousSpanPlan, spanPlan, canvasSize)) {
        continue;
      }
      if (tryApplyDirectFirstImmediateSpan(i, spanPlan, offCanvas)) {
        continue;
      }
      if (offCanvas) {
        holdEmptySegment(i);
      } else {
        if (surfaceBudgetExhaustedThisFrame_) {
          // INVARIANT: Stop on a latched budget, which refuses every further allocation of this
          // frame. The remaining slots stay dirty for the next frame.
          return;
        }
        std::unique_ptr<RendererInterface> offscreen;
        {
          ZoneScopedN("Compositor::segment::createOffscreen");
          offscreen = acquireOffscreen();
        }
        UTILS_RELEASE_ASSERT(offscreen != nullptr);
        RenderViewport slotViewport = viewport;
        Transform2d slotSurfaceFromCanvas = surfaceFromCanvas;
        Vector2d slotOffset = Vector2d::Zero();
        if (useTight) {
          slotViewport.size = tightBoundsSnapped.size();
          slotSurfaceFromCanvas =
              surfaceFromCanvas * Transform2d::Translate(-tightBoundsSnapped.topLeft);
          slotOffset = tightBoundsSnapped.topLeft;
        }
        {
          ZoneScopedN("Compositor::segment::drawEntityRange");
          if (!rasterizeSegmentSlot(i, std::move(offscreen), paintOrder[startIdx],
                                    paintOrder[endIdx], slotViewport, slotSurfaceFromCanvas,
                                    previousSpanPlan, spanPlan, canvasSize)) {
            return;
          }
        }
        staticSegmentOffsets_[i] = slotOffset;
      }
    }
    const auto segmentRasterizeEnd = std::chrono::steady_clock::now();
    const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                               segmentRasterizeEnd - segmentRasterizeStart)
                               .count();
    double elapsedMs = static_cast<double>(elapsedUs) / 1000.0;
    if (staticSpanRasterizeElapsedMsForTesting_.has_value()) {
      elapsedMs = *staticSpanRasterizeElapsedMsForTesting_;
    }
    spanPlan.measuredRasterizeMs = elapsedMs;
    // INVARIANT: Decide from the geometry estimate, never from the measured time, or the
    // presentation depends on the machine's load.
    const double estimatedRasterizeMs =
        EstimateStaticSpanRasterizeMs(spanPlan.estimatedDrawOps, spanPlan.estimatedPathVerbs,
                                      spanPlan.estimatedUsesAreaCostlyPaint,
                                      static_cast<double>(spanPlan.estimatedRetainedBytes) / 4.0,
                                      config_.promotionPolicy == PromotionPolicy::DirectFirst,
                                      renderer().supportsTextureSnapshotCompositing());
    spanPlan.estimatedRasterizeMs = estimatedRasterizeMs;
    spanPlan.immediateBudgetMs = ImmediateStaticSpanBudgetMs();
    if (config_.immediateStaticSpans && IsStaticSpanImmediateSafe(spanPlan)) {
      const double budgetChargeMs = ImmediateStaticSpanBudgetChargeMs(estimatedRasterizeMs);
      spanPlan.immediateBudgetChargeMs = budgetChargeMs;
      if (spanPlan.staticHeuristicImmediate) {
        spanPlan.mode = StaticSpanMode::Immediate;
        immediateBudgetUsedMs += budgetChargeMs;
      } else if (config_.dynamicImmediateStaticSpans &&
                 estimatedRasterizeMs <= spanPlan.immediateBudgetMs &&
                 immediateBudgetUsedMs + budgetChargeMs <= spanPlan.immediateBudgetMs) {
        spanPlan.mode = StaticSpanMode::Immediate;
        spanPlan.dynamicHeuristicImmediate = true;
        immediateBudgetUsedMs += budgetChargeMs;
      }
    }
    if (wasDynamicImmediate && spanPlan.mode != StaticSpanMode::Immediate &&
        estimatedRasterizeMs > spanPlan.immediateBudgetMs) {
      spanPlan.demotedDynamicImmediate = true;
    }
    if (!segmentIsEmpty) {
      if (config_.immediateStaticSpans && !spanPlan.demotedDynamicImmediate &&
          IsBoundedMultiDrawStaticSpan(spanPlan)) {
        spanPlan.mode = StaticSpanMode::Immediate;
        spanPlan.staticHeuristicImmediate = true;
        spanPlan.immediateBudgetChargeMs = ImmediateStaticSpanBudgetChargeMs(estimatedRasterizeMs);
      }
      const bool chargeAsImmediate = wasImmediate || spanPlan.mode == StaticSpanMode::Immediate;
      if (chargeAsImmediate) {
        lastRenderFrameStats_.immediateRasterizeMs += elapsedMs;
        ++lastRenderFrameStats_.immediateTileCount;
      } else {
        lastRenderFrameStats_.cachedRasterizeMs += elapsedMs;
        ++lastRenderFrameStats_.cachedTileCount;
      }
    }
    staticSpanPlans_[i] = spanPlan;
    // INVARIANT: Do not redraw a texture-backed immediate span every frame. A new snapshot has a
    // new identity even with the same pixels, which would advance the generation and replace the
    // cached GPU texture.
    staticSegmentDirty_[i] = spanPlan.mode == StaticSpanMode::Immediate &&
                             !renderer().supportsTextureSnapshotCompositing();
    // INVARIANT: Advance the generation only when the pixels or the offset changed. The editor
    // uploads a tile again on a new generation, and an immediate bitmap segment is redrawn every
    // frame. See SelectionToActiveDragDoesNotAdvanceUnchangedTileGenerations.
    if (i < staticSegmentGeneration_.size()) {
      const bool offsetUnchanged =
          (staticSegmentOffsets_[i] - previousSegmentOffset).lengthSquared() == 0.0;
      const bool contentUnchanged = offsetUnchanged &&
                                    staticSegmentTextures_[i] == previousSegmentTexture &&
                                    BitmapPixelsEqual(staticSegments_[i], previousSegmentBitmap);
      if (!contentUnchanged || staticSegmentGeneration_[i] == 0) {
        staticSegmentGeneration_[i] = nextTileGeneration_++;
      }
    }
    if (i < staticSegmentLastRasterizeMs_.size()) {
      staticSegmentLastRasterizeMs_[i] = elapsedMs;
    }
    if (!segmentIsEmpty) {
      // INVARIANT: Yield only after the timing stamp, or the reported rasterize time includes the
      // yield.
      yieldBetweenTiles();
    }
  }
}

bool CompositorController::staticSegmentStateSized(size_t count) const {
  return staticSegments_.size() == count && staticSegmentTextures_.size() == count &&
         staticSegmentStyleWorkIncomplete_.size() == count && staticSegmentDirty_.size() == count &&
         staticSegmentGeneration_.size() == count && staticSegmentOffsets_.size() == count &&
         staticSegmentLastRasterizeMs_.size() == count && staticSpanPlans_.size() == count;
}

bool CompositorController::resyncSegmentsToLayerSet(const Vector2i& currentCanvasSize,
                                                    const Transform2d& surfaceFromCanvas) {
  const size_t newCount = layers_.size() + 1;

  const bool canvasChanged = staticSegmentsCanvas_ != currentCanvasSize;
  const bool surfaceChanged =
      hasStaticSegmentsSurfaceFromCanvas_ &&
      !SameTransformNear(staticSegmentsSurfaceFromCanvas_, surfaceFromCanvas);

  const bool parallelStateSized = staticSegmentStateSized(newCount);
  bool boundariesUnchanged = staticSegmentBoundaries_.size() == newCount;
  for (size_t i = 0; boundariesUnchanged && i < newCount; ++i) {
    const Entity left = (i == 0) ? entt::null : layers_[i - 1].entity();
    const Entity right = (i == layers_.size()) ? entt::null : layers_[i].entity();
    boundariesUnchanged = staticSegmentBoundaries_[i] == std::pair{left, right};
  }
  if (!canvasChanged && !surfaceChanged && hasStaticSegmentsSurfaceFromCanvas_ &&
      parallelStateSized && boundariesUnchanged) {
    return std::any_of(staticSegmentDirty_.begin(), staticSegmentDirty_.end(),
                       [](bool dirty) { return dirty; });
  }

  std::vector<std::pair<Entity, Entity>> newBoundaries(newCount);
  for (size_t i = 0; i < newCount; ++i) {
    const Entity left = (i == 0) ? entt::null : layers_[i - 1].entity();
    const Entity right = (i == layers_.size()) ? entt::null : layers_[i].entity();
    newBoundaries[i] = {left, right};
  }

  ++fastPathCounters_.segmentResyncRebuilds;

  std::vector<RendererBitmap> newSegments(newCount);
  std::vector<bool> newStyleWorkIncomplete(newCount, false);
  std::vector<std::shared_ptr<const RendererTextureSnapshot>> newTextures(newCount);
  std::vector<bool> newDirty(newCount, true);
  std::vector<uint64_t> newGeneration(newCount, 0);
  std::vector<Vector2d> newOffsets(newCount, Vector2d::Zero());
  std::vector<double> newLastRasterizeMs(newCount, 0.0);
  std::vector<StaticSpanPlan> newPlans(newCount);

  if (!canvasChanged && !surfaceChanged && !staticSegments_.empty()) {
    for (size_t i = 0; i < newCount; ++i) {
      const auto& [left, right] = newBoundaries[i];
      for (size_t j = 0; j < staticSegmentBoundaries_.size(); ++j) {
        if (staticSegmentBoundaries_[j].first == left &&
            staticSegmentBoundaries_[j].second == right) {
          newSegments[i] = std::move(staticSegments_[j]);
          if (j < staticSegmentStyleWorkIncomplete_.size()) {
            newStyleWorkIncomplete[i] = staticSegmentStyleWorkIncomplete_[j];
          }
          if (j < staticSegmentTextures_.size()) {
            newTextures[i] = std::move(staticSegmentTextures_[j]);
          }
          const bool wasDirty = j < staticSegmentDirty_.size() ? staticSegmentDirty_[j] : false;
          newDirty[i] = wasDirty || (newSegments[i].empty() && newTextures[i] == nullptr);
          if (j < staticSegmentGeneration_.size()) {
            // INVARIANT: Keep the old generation, or the editor uploads an unchanged texture again.
            newGeneration[i] = staticSegmentGeneration_[j];
          }
          if (j < staticSegmentOffsets_.size()) {
            // INVARIANT: Move the offset together with its bitmap, or the crop draws at the canvas
            // origin.
            newOffsets[i] = staticSegmentOffsets_[j];
          }
          if (j < staticSegmentLastRasterizeMs_.size()) {
            newLastRasterizeMs[i] = staticSegmentLastRasterizeMs_[j];
          }
          if (j < staticSpanPlans_.size()) {
            newPlans[i] = staticSpanPlans_[j];
            newPlans[i].slotIndex = i;
          }
          break;
        }
      }
    }
  }

  for (size_t i = 0; i < newCount; ++i) {
    if (newGeneration[i] == 0) {
      newGeneration[i] = nextTileGeneration_++;
    }
  }

  staticSegments_ = std::move(newSegments);
  staticSegmentStyleWorkIncomplete_ = std::move(newStyleWorkIncomplete);
  staticSegmentTextures_ = std::move(newTextures);
  staticSegmentDirty_ = std::move(newDirty);
  staticSegmentBoundaries_ = std::move(newBoundaries);
  staticSegmentGeneration_ = std::move(newGeneration);
  staticSegmentOffsets_ = std::move(newOffsets);
  staticSegmentLastRasterizeMs_ = std::move(newLastRasterizeMs);
  staticSpanPlans_ = std::move(newPlans);
  staticSegmentsCanvas_ = currentCanvasSize;
  staticSegmentsSurfaceFromCanvas_ = surfaceFromCanvas;
  hasStaticSegmentsSurfaceFromCanvas_ = true;
  staticSegmentsLayerCount_ = layers_.size();

  return canvasChanged || surfaceChanged ||
         std::any_of(staticSegmentDirty_.begin(), staticSegmentDirty_.end(),
                     [](bool dirty) { return dirty; });
}

std::vector<CompositorTile> CompositorController::snapshotTilesForUpload(
    CompositorTileBitmapPayload payload) const {
  // INVARIANT: A segment's tile id comes from its two neighbor layers, not from its index. An index
  // id changes when a drag splits a segment, and the editor would upload every later tile again.
  std::vector<CompositorTile> tiles;
  tiles.reserve(layers_.size() + staticSegments_.size());
  uint32_t paintIdx = 0;
  const auto segmentOffsetAt = [this](size_t idx) {
    return idx < staticSegmentOffsets_.size() ? staticSegmentOffsets_[idx] : Vector2d::Zero();
  };
  const auto segmentTextureAt =
      [this](size_t idx) -> std::shared_ptr<const RendererTextureSnapshot> {
    return idx < staticSegmentTextures_.size() ? staticSegmentTextures_[idx] : nullptr;
  };
  const auto segmentImmediateAt = [this](size_t idx) {
    return idx < staticSpanPlans_.size() && staticSpanPlans_[idx].mode == StaticSpanMode::Immediate;
  };
  const auto includePayload = [payload](bool hasPayload, bool isDragTarget, bool immediate) {
    if (!hasPayload) {
      return false;
    }
    switch (payload) {
      case CompositorTileBitmapPayload::All: return true;
      case CompositorTileBitmapPayload::DragTargetOnly: return isDragTarget;
      case CompositorTileBitmapPayload::ImmediateOnly: return immediate;
      case CompositorTileBitmapPayload::ImmediateAndDragTargetOnly:
        return immediate || isDragTarget;
      case CompositorTileBitmapPayload::MetadataOnly: return false;
    }
    return false;
  };
  for (size_t i = 0; i < layers_.size(); ++i) {
    const auto& boundary = (i < staticSegmentBoundaries_.size())
                               ? staticSegmentBoundaries_[i]
                               : std::pair<Entity, Entity>{entt::null, entt::null};
    const uint64_t segGen = (i < staticSegmentGeneration_.size()) ? staticSegmentGeneration_[i] : 0;
    const RendererBitmap* segBitmap =
        (i < staticSegments_.size() && HasPublicTileBitmap(staticSegments_[i]))
            ? &staticSegments_[i]
            : nullptr;
    const std::shared_ptr<const RendererTextureSnapshot> segTexture = segmentTextureAt(i);
    if (segBitmap != nullptr || segTexture != nullptr) {
      const bool immediate = segmentImmediateAt(i);
      const bool includeSegPayload =
          includePayload(/*hasPayload=*/true, /*isDragTarget=*/false, immediate);
      const Vector2i bitmapDims =
          segBitmap != nullptr ? segBitmap->dimensions : segTexture->dimensions();
      tiles.push_back(CompositorTile{
          .tileId = SegmentTileId(boundary.first, boundary.second),
          .generation = segGen,
          .paintOrderIndex = paintIdx++,
          .bitmap = includeSegPayload && segBitmap != nullptr ? *segBitmap : RendererBitmap{},
          .textureSnapshot = includeSegPayload ? segTexture : nullptr,
          .bitmapDims = bitmapDims,
          .layerEntity = entt::null,
          .canvasOffsetPx = segmentOffsetAt(i),
          .canvasFromBitmap = Transform2d(),
          .isDragTarget = false,
          .immediate = immediate,
      });
    }
    const auto& layer = layers_[i];
    const RendererBitmap* layerBitmap = PublicLayerBitmap(layer);
    const std::shared_ptr<const RendererTextureSnapshot> layerTexture = layer.textureSnapshot();
    const bool isDragTarget =
        layer.entity() == splitStaticLayersEntity_ || isActiveDragTarget(layer.entity());
    const bool immediate = layer.isImmediate();
    const bool includeLayerPayload =
        includePayload(layerBitmap != nullptr || layerTexture != nullptr, isDragTarget, immediate);
    tiles.push_back(CompositorTile{
        .tileId = kLayerTileBit | static_cast<uint64_t>(entt::to_integral(layer.entity())),
        .generation = layer.generation(),
        .paintOrderIndex = paintIdx++,
        .bitmap = includeLayerPayload && layerBitmap != nullptr ? *layerBitmap : RendererBitmap{},
        .textureSnapshot = includeLayerPayload ? layerTexture : nullptr,
        .bitmapDims = layerBitmap != nullptr ? layerBitmap->dimensions
                                             : (layerTexture != nullptr ? layerTexture->dimensions()
                                                                        : Vector2i::Zero()),
        .layerEntity = layer.entity(),
        .canvasOffsetPx = layer.canvasOffset(),
        .canvasFromBitmap = layer.canvasFromBitmap(),
        .isDragTarget = isDragTarget,
        .immediate = immediate,
        .opacity = layer.opacity(),
    });
  }
  const size_t tailIdx = layers_.size();
  const auto& tailBoundary = (tailIdx < staticSegmentBoundaries_.size())
                                 ? staticSegmentBoundaries_[tailIdx]
                                 : std::pair<Entity, Entity>{entt::null, entt::null};
  const uint64_t tailGen =
      (tailIdx < staticSegmentGeneration_.size()) ? staticSegmentGeneration_[tailIdx] : 0;
  const RendererBitmap* tailBitmap =
      (tailIdx < staticSegments_.size() && HasPublicTileBitmap(staticSegments_[tailIdx]))
          ? &staticSegments_[tailIdx]
          : nullptr;
  const std::shared_ptr<const RendererTextureSnapshot> tailTexture = segmentTextureAt(tailIdx);
  if (tailBitmap != nullptr || tailTexture != nullptr) {
    const bool immediate = segmentImmediateAt(tailIdx);
    const bool includeTailPayload =
        includePayload(/*hasPayload=*/true, /*isDragTarget=*/false, immediate);
    const Vector2i bitmapDims =
        tailBitmap != nullptr ? tailBitmap->dimensions : tailTexture->dimensions();
    tiles.push_back(CompositorTile{
        .tileId = SegmentTileId(tailBoundary.first, tailBoundary.second),
        .generation = tailGen,
        .paintOrderIndex = paintIdx,
        .bitmap = includeTailPayload && tailBitmap != nullptr ? *tailBitmap : RendererBitmap{},
        .textureSnapshot = includeTailPayload ? tailTexture : nullptr,
        .bitmapDims = bitmapDims,
        .layerEntity = entt::null,
        .canvasOffsetPx = segmentOffsetAt(tailIdx),
        .canvasFromBitmap = Transform2d(),
        .isDragTarget = false,
        .immediate = immediate,
    });
  }
  return tiles;
}

bool CompositorController::hasCompletePaintOrderTilePayloads() const {
  for (const CompositorLayer& layer : layers_) {
    if (!layer.hasRenderablePayload()) {
      return false;
    }
  }
  for (size_t index = 0; index < staticSpanPlans_.size(); ++index) {
    if (staticSpanPlans_[index].firstEntity == entt::null ||
        staticSpanPlans_[index].lastEntity == entt::null) {
      continue;
    }
    // INVARIANT: Count a placeholder bitmap as a payload. It marks a span with nothing on this
    // raster, and the tile set would otherwise never be complete.
    const bool hasBitmap = index < staticSegments_.size() && !staticSegments_[index].empty();
    const bool hasTexture =
        index < staticSegmentTextures_.size() && staticSegmentTextures_[index] != nullptr;
    if (!hasBitmap && !hasTexture) {
      return false;
    }
  }
  return true;
}

bool CompositorController::hasCompleteTileSetForPresentation() const {
  const size_t segmentCount = layers_.size() + 1u;
  const std::array<size_t, 4> segmentStorageSizes = {
      staticSegments_.size(), staticSegmentTextures_.size(), staticSegmentDirty_.size(),
      staticSpanPlans_.size()};
  if (!std::ranges::all_of(segmentStorageSizes,
                           [segmentCount](size_t size) { return size == segmentCount; })) {
    return false;
  }
  if (lastRenderFrameStats_.textureAllocationFailureCount != 0 ||
      !hasCompletePaintOrderTilePayloads()) {
    return false;
  }
  for (size_t index = 0; index < segmentCount; ++index) {
    const bool hasPayload =
        !staticSegments_[index].empty() || staticSegmentTextures_[index] != nullptr;
    if (!hasPayload &&
        (staticSegmentDirty_[index] || staticSpanPlans_[index].firstEntity != entt::null)) {
      return false;
    }
  }
  return true;
}

bool CompositorController::hasBudgetDirectSlot(const Vector2i& canvasSize) const {
  const bool directLayer = std::ranges::any_of(layers_, [&](const CompositorLayer& layer) {
    return layer.immediatePlan().budgetImmediate &&
           layer.immediatePlan().budgetCanvasSize == canvasSize;
  });
  return directLayer || std::ranges::any_of(staticSpanPlans_, [&](const StaticSpanPlan& plan) {
           return plan.budgetImmediate && plan.budgetCanvasSize == canvasSize &&
                  plan.mode == StaticSpanMode::Immediate;
         });
}

bool CompositorController::layersHavePayloadOrDrawDirectly(const Vector2i& canvasSize) const {
  return std::ranges::all_of(layers_, [&](const CompositorLayer& layer) {
    const ImmediateLayerPlan& plan = layer.immediatePlan();
    return layer.hasRenderablePayload() || plan.immediate ||
           (plan.budgetImmediate && plan.budgetCanvasSize == canvasSize);
  });
}

bool CompositorController::spansHavePayloadOrDrawDirectly(const Vector2i& canvasSize) const {
  (void)canvasSize;
  for (size_t index = 0; index < staticSpanPlans_.size(); ++index) {
    const StaticSpanPlan& plan = staticSpanPlans_[index];
    const bool emptySpan = plan.firstEntity == entt::null || plan.lastEntity == entt::null;
    const bool hasBitmap = index < staticSegments_.size() && !staticSegments_[index].empty();
    const bool hasTexture =
        index < staticSegmentTextures_.size() && staticSegmentTextures_[index] != nullptr;
    const bool drawnDirectly = plan.mode == StaticSpanMode::Immediate;
    if (!emptySpan && !hasBitmap && !hasTexture && !drawnDirectly) {
      return false;
    }
  }
  return true;
}

void CompositorController::noteFlatFrameDrawn() {
  const RendererResourceStats stats = renderer().resourceStats();
  // INVARIANT: Check the surface count too, not only the refusal. A refused nested surface leaves
  // the allocated frame target valid.
  const bool targetRefused =
      stats.surfaceBudgetSupported && stats.surfaceBudgetRejected && stats.surfaceCount == 0;
  flatFrameDrawnThisFrame_ = !targetRefused;
}

bool CompositorController::tryApplyDirectFirstImmediateSpan(size_t index, StaticSpanPlan& spanPlan,
                                                            bool offCanvas) {
  if (offCanvas || config_.promotionPolicy != PromotionPolicy::DirectFirst ||
      config_.preserveCompleteTileSet || !activeHints_.empty() ||
      owningTilesDragTarget_ != entt::null) {
    return false;
  }
  if (!config_.immediateStaticSpans || !spanPlan.staticHeuristicImmediate ||
      spanPlan.estimatedUsesAreaCostlyPaint) {
    return false;
  }
  const double estimatedRasterizeMs = EstimateStaticSpanRasterizeMs(
      spanPlan.estimatedDrawOps, spanPlan.estimatedPathVerbs, spanPlan.estimatedUsesAreaCostlyPaint,
      static_cast<double>(spanPlan.estimatedRetainedBytes) / 4.0, /*directFirstPolicy=*/true,
      renderer().supportsTextureSnapshotCompositing());
  spanPlan.mode = StaticSpanMode::Immediate;
  spanPlan.estimatedRasterizeMs = estimatedRasterizeMs;
  spanPlan.immediateBudgetMs = ImmediateStaticSpanBudgetMs();
  spanPlan.immediateBudgetChargeMs = ImmediateStaticSpanBudgetChargeMs(estimatedRasterizeMs);
  staticSegments_[index] = RendererBitmap{};
  staticSegmentTextures_[index].reset();
  staticSegmentStyleWorkIncomplete_[index] = false;
  staticSegmentOffsets_[index] = Vector2d::Zero();
  staticSpanPlans_[index] = spanPlan;
  staticSegmentDirty_[index] = false;
  ++lastRenderFrameStats_.immediateTileCount;
  return true;
}

bool CompositorController::directFirstFrameStandsInForTiles() const {
  return config_.promotionPolicy == PromotionPolicy::DirectFirst &&
         (directModeActive_ || hasPayloadlessImmediateSlot());
}

bool CompositorController::composedFrameStandsInForTiles() const {
  if (hasCompleteTileSetForPresentation()) {
    return false;
  }
  if (flatFrameDrawnThisFrame_) {
    return true;
  }
  const bool frameComplete = mainFrameComposedThisFrame_ &&
                             lastRenderFrameStats_.textureAllocationFailureCount == 0 &&
                             lastRenderFrameStats_.composePayloadRefusalCount == 0;
  if (!frameComplete || !hasLastViewport_) {
    return false;
  }
  const Vector2i canvasSize = BitmapDimensionsForViewport(lastViewport_);
  return (hasBudgetDirectSlot(canvasSize) || directFirstFrameStandsInForTiles()) &&
         layersHavePayloadOrDrawDirectly(canvasSize) && spansHavePayloadOrDrawDirectly(canvasSize);
}

bool CompositorController::beginMainCompose(const RenderViewport& viewport) {
  if (canSkipMainCompose(viewport)) {
    return false;
  }
  ++lastRenderFrameStats_.mainComposeCount;
  flatFrameDrawnThisFrame_ = false;
  renderer().beginFrame(viewport);
  if (!frameTargetRefused()) {
    return true;
  }
  // INVARIANT: Do not draw after a refused frame target. The draws would write into a missing
  // surface.
  renderer().endFrame();
  mainFrameComposedThisFrame_ = false;
  mainRendererHasCachedFrame_ = false;
  return false;
}

bool CompositorController::frameTargetRefused() const {
  const RendererResourceStats stats = renderer().resourceStats();
  return stats.surfaceBudgetSupported && stats.surfaceBudgetRejected;
}

bool CompositorController::canSkipMainCompose(const RenderViewport& viewport) const {
  const bool owningTilesPresentFrame = owningTilesDragHeldThisFrame_ &&
                                       owningTilesDragTarget_ != entt::null &&
                                       hasCompleteTileSetForPresentation();
  const bool tilesPresentFrame = hasSplitStaticLayers() || owningTilesPresentFrame;
  // INVARIANT: Compose when a slot is presented directly. It has no tile, so only the composed
  // frame shows it.
  return skipMainComposeDuringSplit_ && tilesPresentFrame && mainRendererHasCachedFrame_ &&
         !config_.verifyPixelIdentity &&
         !hasBudgetDirectSlot(BitmapDimensionsForViewport(viewport)) &&
         !hasPayloadlessImmediateSlot();
}

void CompositorController::recordComposePayloadRefusal() {
  ++lastRenderFrameStats_.composePayloadRefusalCount;
  ++lastRenderFrameStats_.composePayloadRefusalTotal;
}

bool CompositorController::composePayload(
    const RendererBitmap* bitmap, const std::shared_ptr<const RendererTextureSnapshot>& texture,
    const Transform2d& canvasFromPayload, bool textureMode, double opacity) {
  const Vector2i payloadDims = ComposePayloadDimensions(bitmap, texture);
  if (payloadDims.x <= 0 || payloadDims.y <= 0) {
    return true;
  }
  ImageParams params;
  params.targetRect = Box2d(Vector2d::Zero(), Vector2d(static_cast<double>(payloadDims.x),
                                                       static_cast<double>(payloadDims.y)));
  params.opacity = opacity;
  // INVARIANT: Reset the paint. A backend that applies paint state to bitmap payloads would
  // otherwise style the tile like the previous element.
  renderer().setPaint(PaintParams{});
  renderer().setTransform(canvasFromPayload);
  if (texture != nullptr) {
    if (renderer().drawTextureSnapshot(*texture, params.targetRect, opacity)) {
      return true;
    }
    if (textureMode) {
      recordComposePayloadRefusal();
      return false;
    }
  }
  if (bitmap != nullptr && HasPublicTileBitmap(*bitmap)) {
    if (textureMode) {
      // INVARIANT: Do not ask for another raster of the tile. An offscreen without textures yields
      // a bitmap again, so the tile would rasterize every frame.
      recordComposePayloadRefusal();
      return true;
    }
    // INVARIANT: Keep the direct premultiplied draw. An ImageResource would convert the whole pixel
    // buffer twice for each payload and frame.
    renderer().drawBitmap(*bitmap, params);
  }
  return true;
}

void CompositorController::releaseLayerPayloadsOfAnotherRaster(
    const Vector2i& canvasSize, const Transform2d& surfaceFromCanvas) {
  for (CompositorLayer& layer : layers_) {
    // INVARIANT: Every payload setter records a raster. A setter that does not would keep a stale
    // payload here.
    const std::optional<CompositorLayer::PayloadRaster>& raster = layer.payloadRaster();
    if (!raster.has_value() || SameRasterUpToTranslation(*raster, canvasSize, surfaceFromCanvas)) {
      continue;
    }
    layer.releasePayload();
    layer.markDirty();
  }
}

void CompositorController::markRefusedTilesDirty(const std::vector<Entity>& refusedLayers,
                                                 const std::vector<size_t>& refusedSegments) {
  for (const Entity entity : refusedLayers) {
    if (CompositorLayer* layer = findLayer(entity)) {
      layer->markDirty();
    }
  }
  for (const size_t segmentIndex : refusedSegments) {
    if (segmentIndex < staticSegmentDirty_.size()) {
      staticSegmentDirty_[segmentIndex] = true;
    }
  }
}

bool CompositorController::composePayloadWithProvenance(
    const RendererBitmap* bitmap, const std::shared_ptr<const RendererTextureSnapshot>& texture,
    const Transform2d& canvasFromPayload, bool textureMode, bool styleWorkIncomplete,
    double opacity) {
  const bool composed = composePayload(bitmap, texture, canvasFromPayload, textureMode, opacity);
  const bool contributes =
      texture != nullptr || (!textureMode && bitmap != nullptr && HasPublicTileBitmap(*bitmap));
  if (composed && contributes && styleWorkIncomplete) {
    composedStyleWorkIncomplete_ = true;
  }
  return composed;
}

void CompositorController::composeLayers(const RenderViewport& viewport,
                                         const Transform2d& surfaceFromCanvas) {
  ZoneScopedN("Compositor::composeLayersImpl");

  const auto composeStart = std::chrono::steady_clock::now();
  if (!beginMainCompose(viewport)) {
    return;
  }

  const auto drawImmediateSpan = [&](size_t segmentIndex) {
    if (segmentIndex >= staticSpanPlans_.size()) {
      return false;
    }
    const StaticSpanPlan& spanPlan = staticSpanPlans_[segmentIndex];
    if (spanPlan.mode != StaticSpanMode::Immediate || spanPlan.firstEntity == entt::null ||
        spanPlan.lastEntity == entt::null) {
      return false;
    }

    const auto directStart = std::chrono::steady_clock::now();
    RendererDriver driver(renderer(), false, nullptr, styleWork_);
    driver.drawEntityRangeIntoCurrentFrame(document().registry(), spanPlan.firstEntity,
                                           spanPlan.lastEntity, viewport, surfaceFromCanvas);
    const auto directEnd = std::chrono::steady_clock::now();
    const auto elapsedUs =
        std::chrono::duration_cast<std::chrono::microseconds>(directEnd - directStart).count();
    lastRenderFrameStats_.immediateRasterizeMs += static_cast<double>(elapsedUs) / 1000.0;
    return true;
  };

  const bool textureMode = renderer().supportsTextureSnapshotCompositing();
  const auto drawPayload = [&](const RendererBitmap* bitmap,
                               const std::shared_ptr<const RendererTextureSnapshot>& texture,
                               const Transform2d& canvasFromPayload, bool styleWorkIncomplete,
                               double opacity) {
    return composePayloadWithProvenance(bitmap, texture, canvasFromPayload, textureMode,
                                        styleWorkIncomplete, opacity);
  };

  if (staticSegmentComposeDeclines_.size() != staticSegments_.size()) {
    staticSegmentComposeDeclines_.assign(staticSegments_.size(), 0);
  }
  std::vector<Entity> refusedLayers;
  std::vector<size_t> refusedSegments;
  const auto drawLayer = [&](CompositorLayer& layer) {
    // INVARIANT: Blit the retained payload under a pure translation, because a direct draw can show
    // the layer at its old place. Draw isolated effects directly under a scale or rotation, because
    // resampling their payload changes the pixels.
    const bool nonTranslationTransform = !layer.canvasFromBitmap().isTranslation();
    const bool resampleSensitiveEffect =
        (layer.fallbackReasons() & (FallbackReason::Filter | FallbackReason::ClipPath |
                                    FallbackReason::Mask | FallbackReason::IsolatedLayer)) !=
        FallbackReason::None;
    const bool shouldDirectComposeLayer =
        ShouldDirectComposeLayer(layer) || (nonTranslationTransform && resampleSensitiveEffect);
    const bool blitRetainedTranslation = shouldDirectComposeLayer && layer.hasRenderablePayload() &&
                                         !layer.canvasFromBitmap().isIdentity() &&
                                         layer.canvasFromBitmap().isTranslation();
    if (shouldDirectComposeLayer && !blitRetainedTranslation) {
      const auto directStart = std::chrono::steady_clock::now();
      RendererDriver driver(renderer(), false, nullptr, styleWork_);
      driver.drawEntityRangeIntoCurrentFrame(document().registry(), layer.firstEntity(),
                                             layer.lastEntity(), viewport, surfaceFromCanvas);
      const auto directEnd = std::chrono::steady_clock::now();
      const auto elapsedUs =
          std::chrono::duration_cast<std::chrono::microseconds>(directEnd - directStart).count();
      lastRenderFrameStats_.immediateRasterizeMs += static_cast<double>(elapsedUs) / 1000.0;
      return;
    }
    if (!layer.hasRenderablePayload()) {
      return;
    }
    // INVARIANT: The canvas offset applies first, then the drift since the last raster. Snap pure
    // translations to whole pixels, or the blit resamples the payload.
    const Vector2d offset = layer.canvasOffset();
    Transform2d canvasFromBitmap = layer.canvasFromBitmap();
    if (canvasFromBitmap.isTranslation()) {
      const Vector2d t = canvasFromBitmap.translation();
      canvasFromBitmap =
          Transform2d::Translate(std::round(t.x + offset.x), std::round(t.y + offset.y));
    } else {
      canvasFromBitmap = Transform2d::Translate(offset) * canvasFromBitmap;
    }
    const RendererBitmap* bitmap = layer.hasValidBitmap() ? &layer.bitmap() : nullptr;
    if (drawPayload(bitmap, layer.textureSnapshot(), canvasFromBitmap, layer.styleWorkIncomplete(),
                    layer.opacity())) {
      layer.clearComposeDeclines();
    } else if (layer.recordComposeDecline() < 2) {
      // INVARIANT: Stop after two declines in a row. One new raster recovers from a device change,
      // but a payload that is declined again would rasterize every frame.
      refusedLayers.push_back(layer.entity());
    }
  };

  const auto drawSegment = [&](size_t segmentIndex) {
    if (drawImmediateSpan(segmentIndex)) {
      return;
    }

    const Vector2d segmentOffset = segmentIndex < staticSegmentOffsets_.size()
                                       ? staticSegmentOffsets_[segmentIndex]
                                       : Vector2d::Zero();
    const std::shared_ptr<const RendererTextureSnapshot> segmentTexture =
        segmentIndex < staticSegmentTextures_.size() ? staticSegmentTextures_[segmentIndex]
                                                     : nullptr;
    if (drawPayload(&staticSegments_[segmentIndex], segmentTexture,
                    Transform2d::Translate(segmentOffset),
                    staticSegmentStyleWorkIncomplete_[segmentIndex], 1.0)) {
      staticSegmentComposeDeclines_[segmentIndex] = 0;
    } else if (staticSegmentComposeDeclines_[segmentIndex] < 2 &&
               ++staticSegmentComposeDeclines_[segmentIndex] < 2) {
      refusedSegments.push_back(segmentIndex);
    }
  };

  if (!staticSegments_.empty()) {
    for (size_t i = 0; i < layers_.size(); ++i) {
      drawSegment(i);
      drawLayer(layers_[i]);
    }
    drawSegment(staticSegments_.size() - 1u);
  }
  markRefusedTilesDirty(refusedLayers, refusedSegments);

  renderer().endFrame();
  // INVARIANT: Do not check the budget here. A nested surface that was refused after the frame
  // target was allocated leaves the composed frame valid.
  mainFrameComposedThisFrame_ = true;
  lastRenderFrameStats_.mainComposeMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - composeStart)
          .count();
  mainRendererHasCachedFrame_ = true;
}

}  // namespace donner::svg::compositor
