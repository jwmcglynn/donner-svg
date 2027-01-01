#include "donner/svg/compositor/CompositorController.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/heap.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/editor/TracyWrapper.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/components/ReferenceInvalidation.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/RenderTargetComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/SelectorDependencySummary.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/compositor/CompositorControllerInternal.h"
#include "donner/svg/compositor/CompositorHintComponent.h"
#include "donner/svg/compositor/ComputedLayerAssignmentComponent.h"
#include "donner/svg/compositor/DrawnContent.h"
#include "donner/svg/renderer/PixelFormatUtils.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/common/RenderingInstanceView.h"
#include "donner/svg/resources/ImageResource.h"

namespace donner::svg::compositor {

namespace {

/// Surface pixels per canvas unit of @p surfaceFromCanvas.
double ContentScale(const Transform2d& surfaceFromCanvas) {
  return std::sqrt(std::abs(surfaceFromCanvas.data[0] * surfaceFromCanvas.data[3] -
                            surfaceFromCanvas.data[1] * surfaceFromCanvas.data[2]));
}

/// True when @p raster is larger than @p admitted along either canvas axis or in content scale.
bool RasterOutgrows(const CompositorLayer::AdmissionRaster& raster,
                    const CompositorLayer::AdmissionRaster& admitted) {
  constexpr double kScaleTolerance = 1e-9;
  return raster.canvasSize.x > admitted.canvasSize.x ||
         raster.canvasSize.y > admitted.canvasSize.y ||
         raster.contentScale > admitted.contentScale * (1.0 + kScaleTolerance);
}

/// True when @p a and @p b have the same canvas size and content scale within tolerance.
bool SameAdmissionRaster(const CompositorLayer::AdmissionRaster& a,
                         const CompositorLayer::AdmissionRaster& b) {
  return !RasterOutgrows(a, b) && !RasterOutgrows(b, a);
}

/// True when @p admitted has recorded a settled post-admission memory baseline and the current
/// retained pixel bytes have grown past it.
bool RetainedMemoryExceedsSettledAdmission(const CompositorLayer::AdmissionRaster& admitted,
                                           size_t retainedBytes, size_t heapBitmapBytes) {
  if (!admitted.settledRetainedBytes.has_value()) {
    return false;
  }
  return retainedBytes > *admitted.settledRetainedBytes ||
         (admitted.settledHeapBitmapBytes.has_value() &&
          heapBitmapBytes > *admitted.settledHeapBitmapBytes);
}

struct UnrenderedChangeSummary {
  bool hadUnrenderedChanges = false;
  bool needsFullRebuild = false;
  bool nonPositionDirty = false;
};

bool NeedsFullRebuildForFrame(const Registry& registry, const UnrenderedChangeSummary& unrendered) {
  return unrendered.needsFullRebuild ||
         (registry.ctx().contains<components::RenderTreeState>() &&
          registry.ctx().get<components::RenderTreeState>().needsFullRebuild);
}

bool CanAttemptPrePrepareFastPath(bool documentPrepared, bool needsFullRebuild,
                                  const UnrenderedChangeSummary& unrendered,
                                  const std::vector<Entity>& dirtyEntitySnapshot,
                                  bool hintsScanned) {
  return documentPrepared && !needsFullRebuild && !unrendered.hadUnrenderedChanges &&
         !dirtyEntitySnapshot.empty() && hintsScanned;
}

bool IsFrameCleanBeforePrepare(const std::vector<Entity>& dirtyEntitySnapshot,
                               bool needsFullRebuild, const UnrenderedChangeSummary& unrendered) {
  return dirtyEntitySnapshot.empty() && !needsFullRebuild && !unrendered.hadUnrenderedChanges;
}

UnrenderedChangeSummary CollectUnrenderedChanges(Registry& registry,
                                                 std::vector<Entity>& dirtyEntitySnapshot,
                                                 std::vector<Entity>& transformDirtyEntities) {
  UnrenderedChangeSummary summary;
  const auto* renderState = registry.ctx().find<components::RenderTreeState>();
  if (renderState == nullptr || !renderState->hasUnrenderedChanges) {
    return summary;
  }
  summary.hadUnrenderedChanges = true;
  summary.needsFullRebuild =
      renderState->unrenderedNeedsFullRebuild || renderState->unrenderedDirtyFlags.empty();
  constexpr uint16_t kPositionFlags = components::DirtyFlagsComponent::Layout |
                                      components::DirtyFlagsComponent::Transform |
                                      components::DirtyFlagsComponent::WorldTransform |
                                      components::DirtyFlagsComponent::RenderInstance;
  for (const auto& [entity, flags] : renderState->unrenderedDirtyFlags) {
    if (!registry.valid(entity) ||
        !registry.all_of<components::RenderingInstanceComponent>(entity)) {
      summary.needsFullRebuild = true;
      continue;
    }
    if (std::find(dirtyEntitySnapshot.begin(), dirtyEntitySnapshot.end(), entity) ==
        dirtyEntitySnapshot.end()) {
      dirtyEntitySnapshot.push_back(entity);
    }
    if ((flags & (components::DirtyFlagsComponent::Transform |
                  components::DirtyFlagsComponent::WorldTransform)) != 0 &&
        std::find(transformDirtyEntities.begin(), transformDirtyEntities.end(), entity) ==
            transformDirtyEntities.end()) {
      transformDirtyEntities.push_back(entity);
    }
    if ((flags & ~kPositionFlags) != 0) {
      summary.nonPositionDirty = true;
    }
  }
  return summary;
}

/// Whether any entity still carries a `Style` dirty flag from a write the next prepare has not
/// consumed yet.
bool HasPendingStyleWrite(const Registry& registry) {
  const auto dirtyView = registry.view<const components::DirtyFlagsComponent>();
  for (const Entity entity : dirtyView) {
    if ((dirtyView.get<const components::DirtyFlagsComponent>(entity).flags &
         components::DirtyFlagsComponent::Style) != 0) {
      return true;
    }
  }
  return false;
}

class ScopedFrameResourceBudget {
public:
  explicit ScopedFrameResourceBudget(RendererInterface& renderer) : renderer_(renderer) {
    renderer_.beginFrameResourceScope();
  }

  ~ScopedFrameResourceBudget() { renderer_.endFrameResourceScope(); }

private:
  RendererInterface& renderer_;
};

bool InteractionRasterFitsBudget(const LayerRasterGeometry& geometry) {
  const double pixelWidth = geometry.viewport.size.x * geometry.viewport.devicePixelRatio;
  const double pixelHeight = geometry.viewport.size.y * geometry.viewport.devicePixelRatio;
  return !geometry.interactionBoundsRejected && !geometry.interactionBoundsUnavailable &&
         !geometry.offCanvas && std::isfinite(pixelWidth) && std::isfinite(pixelHeight) &&
         pixelWidth > 0.0 && pixelHeight > 0.0 && pixelWidth <= kMaximumInteractionTileSidePx &&
         pixelHeight <= kMaximumInteractionTileSidePx &&
         pixelWidth * pixelHeight <= static_cast<double>(kMaximumInteractionTilePixels);
}

bool FilterOutputCrossesCanvas(Registry& registry, Entity entity,
                               const LayerRasterGeometry& geometry,
                               const RenderViewport& viewport) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  if (instance == nullptr || !instance->resolvedFilter || !geometry.boundsCanvas.has_value()) {
    return false;
  }
  const Box2d& bounds = *geometry.boundsCanvas;
  return bounds.topLeft.x < 0.0 || bounds.topLeft.y < 0.0 ||
         bounds.bottomRight.x > viewport.size.x || bounds.bottomRight.y > viewport.size.y;
}

bool HasAssignedDescendant(Registry& registry, Entity entity) {
  using TreeComponent = donner::components::TreeComponent;
  std::vector<Entity> stack;
  if (const auto* tree = registry.try_get<TreeComponent>(entity)) {
    for (Entity child = tree->firstChild(); child != entt::null;
         child = registry.get<TreeComponent>(child).nextSibling()) {
      stack.push_back(child);
    }
  }
  while (!stack.empty()) {
    const Entity descendant = stack.back();
    stack.pop_back();
    const auto* assignment = registry.try_get<ComputedLayerAssignmentComponent>(descendant);
    if (assignment != nullptr && assignment->layerId != 0) {
      return true;
    }
    if (const auto* tree = registry.try_get<TreeComponent>(descendant)) {
      for (Entity child = tree->firstChild(); child != entt::null;
           child = registry.get<TreeComponent>(child).nextSibling()) {
        stack.push_back(child);
      }
    }
  }
  return false;
}

// A parent can temporarily own its promoted descendants' pixels only when rasterizing the whole
// subtree against transparency has the same result as the regular paint-order walk. Masks, clips,
// gradients and opacity are evaluated by drawEntityRange inside the parent tile. A non-normal
// blend reads the external backdrop, while a filter may read BackgroundImage, so keep those on
// their existing owning tiles until they can be proven safe individually.
bool CanFlattenInteractionSubtree(Registry& registry, Entity root) {
  using TreeComponent = donner::components::TreeComponent;
  std::vector<Entity> stack{root};
  while (!stack.empty()) {
    const Entity entity = stack.back();
    stack.pop_back();
    if (const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity)) {
      const auto* style =
          instance->styleHandle(registry).try_get<components::ComputedStyleComponent>();
      if (style == nullptr || !style->properties() ||
          style->properties()->mixBlendMode.get().value() != MixBlendMode::Normal ||
          instance->resolvedFilter.has_value()) {
        return false;
      }
    }
    if (const auto* tree = registry.try_get<TreeComponent>(entity)) {
      for (Entity child = tree->firstChild(); child != entt::null;
           child = registry.get<TreeComponent>(child).nextSibling()) {
        stack.push_back(child);
      }
    }
  }
  return true;
}

bool HasAssignedAncestor(Registry& registry, Entity entity) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  Entity cursor = tree != nullptr ? tree->parent() : entt::null;
  while (cursor != entt::null && registry.valid(cursor)) {
    const auto* assignment = registry.try_get<ComputedLayerAssignmentComponent>(cursor);
    if (assignment != nullptr && assignment->layerId != 0) {
      return true;
    }
    const auto* ancestorTree = registry.try_get<donner::components::TreeComponent>(cursor);
    cursor = ancestorTree != nullptr ? ancestorTree->parent() : entt::null;
  }
  return false;
}

bool HasOnlyBucketAssignedAncestors(Registry& registry, Entity entity) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  Entity cursor = tree != nullptr ? tree->parent() : entt::null;
  bool found = false;
  while (cursor != entt::null && registry.valid(cursor)) {
    const auto* assignment = registry.try_get<ComputedLayerAssignmentComponent>(cursor);
    if (assignment != nullptr && assignment->layerId != 0) {
      const auto* hints = registry.try_get<CompositorHintComponent>(cursor);
      if (hints == nullptr || hints->entries.empty() ||
          !std::all_of(hints->entries.begin(), hints->entries.end(), [](const HintEntry& entry) {
            return entry.source == HintSource::ComplexityBucket;
          })) {
        return false;
      }
      found = true;
    }
    const auto* ancestorTree = registry.try_get<donner::components::TreeComponent>(cursor);
    cursor = ancestorTree != nullptr ? ancestorTree->parent() : entt::null;
  }
  return found;
}

bool HasStableDamageMask(const components::RenderingInstanceComponent& instance) {
  if (!instance.mask.has_value() || !instance.mask->valid()) {
    return true;
  }
  const auto layers = instance.mask->layers();
  if (!layers.empty() && (layers.size() != 1 || !layers[0].isMaskElement())) {
    return false;
  }
  // INVARIANT: Read the presented mask, because an animation can switch its units.
  const EntityHandle maskHandle = instance.mask->reference.handle;
  if (!maskHandle.valid()) {
    return false;
  }
  const std::optional<components::MaskComponent> mask =
      components::PresentedMaskComponent(*maskHandle.registry(), maskHandle.entity());
  return mask.has_value() && mask->maskUnits == MaskUnits::UserSpaceOnUse &&
         mask->maskContentUnits == MaskContentUnits::UserSpaceOnUse;
}

bool HasStableDamageNode(const components::RenderingInstanceComponent& instance) {
  const bool unsupportedClip =
      instance.basicClipPath || (instance.clipPath.has_value() && instance.clipPath->valid() &&
                                 instance.clipPath->units != ClipPathUnits::UserSpaceOnUse);
  return !instance.resolvedFilter.has_value() && !instance.markerStart.has_value() &&
         !instance.markerMid.has_value() && !instance.markerEnd.has_value() && !unsupportedClip &&
         HasStableDamageMask(instance);
}

bool InstanceAllowsDamagePatching(Registry& registry,
                                  const components::RenderingInstanceComponent& instance) {
  if (instance.resolvedFilter.has_value() || instance.markerStart.has_value() ||
      instance.markerMid.has_value() || instance.markerEnd.has_value()) {
    return false;
  }
  const auto* style = instance.styleHandle(registry).try_get<components::ComputedStyleComponent>();
  return style != nullptr && style->properties() &&
         style->properties()->mixBlendMode.get().value() == MixBlendMode::Normal;
}

}  // namespace

// World-from-entity transform the next render-tree preparation would stamp on @p entity's
// rendering instance, computed from the live layout state without preparing the document.
Transform2d CurrentWorldFromEntity(Registry& registry, Entity entity) {
  const components::StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry);
  const auto& absolute =
      components::LayoutSystem().getAbsoluteTransformComponent(EntityHandle(registry, entity));
  const Transform2d canvasFromDocument =
      components::LayoutSystem().getCanvasFromDocumentTransform(registry);
  return absolute.worldFromEntity * (absolute.worldIsCanvas ? canvasFromDocument : Transform2d());
}

bool HasStableDamageContext(Registry& registry, Entity child, Entity owner) {
  Entity cursor = child;
  while (cursor != entt::null && registry.valid(cursor)) {
    const auto* instance = registry.try_get<components::RenderingInstanceComponent>(cursor);
    if (instance == nullptr || !HasStableDamageNode(*instance)) {
      return false;
    }
    if (cursor == owner) {
      return true;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(cursor);
    cursor = tree != nullptr ? tree->parent() : entt::null;
  }
  return false;
}

bool OwnerSupportsDamagePatching(Registry& registry, const CompositorLayer& owner) {
  RenderingInstanceView view(registry);
  while (!view.done() && view.currentEntity() != owner.firstEntity()) {
    view.advance();
  }
  while (!view.done()) {
    const Entity entity = view.currentEntity();
    if (!InstanceAllowsDamagePatching(registry, view.get())) {
      return false;
    }
    if (entity == owner.lastEntity()) {
      return true;
    }
    view.advance();
  }
  return false;
}

namespace {

/// Compose translations at or below this many device pixels are rounding in the stamp product, not
/// motion.
constexpr double kComposeTranslationResiduePx = 1e-6;

/// Returns \p canvasFromBitmap, a translation-only compose transform, with a translation within
/// \ref kComposeTranslationResiduePx replaced by exact identity. The inverse stamp times the
/// current transform is exact only at some surface scales, and tile patching requires an identity
/// compose transform.
Transform2d WithoutComposeTranslationResidue(const Transform2d& canvasFromBitmap) {
  const Vector2d translation = canvasFromBitmap.translation();
  if (std::abs(translation.x) <= kComposeTranslationResiduePx &&
      std::abs(translation.y) <= kComposeTranslationResiduePx) {
    return Transform2d();
  }
  return canvasFromBitmap;
}

bool CanReuseImmediateDragLayer(const CompositorLayer& layer, bool rootDirty) {
  return !rootDirty && layer.isImmediate() && !layer.isDirty() && layer.hasRenderablePayload() &&
         layer.bitmapEntityFromWorldTransform().has_value();
}

}  // namespace

CompositorController::CompositorController(
    SVGDocument& document, RendererInterface& renderer, CompositorConfig config,
    std::shared_ptr<components::StyleResourceBudget> styleWork)
    : document_(document),
      renderer_(renderer),
      config_(config),
      styleWork_(styleWork ? std::move(styleWork)
                           : std::make_shared<components::StyleResourceBudget>()),
      mandatoryDetector_(config.mandatoryHintScope),
      // INVARIANT: Keep both thresholds above 1 to avoid ComplexityBucketerConfig's drawEntityRange
      // edge case. Explicit uses 5 so filterPenalty (16) plus entity cost auto-buckets filter
      // groups; DirectFirst uses 48 (4 buckets, 1 reserved) so small groups stay direct.
      complexityBucketer_(config.promotionPolicy == PromotionPolicy::DirectFirst
                              ? ComplexityBucketerConfig{.targetBucketCount = 4,
                                                         .reservedSlots = 1,
                                                         .filterPenalty = 16,
                                                         .maskPenalty = 8,
                                                         .minCostToBucket = 48}
                              : ComplexityBucketerConfig{.minCostToBucket = 5}) {}

CompositorController::~CompositorController() = default;

CompositorController::CompositorController(CompositorController&&) noexcept = default;
CompositorController& CompositorController::operator=(CompositorController&&) noexcept = default;

CompositorController::PromoteResult CompositorController::refusePromotion(
    Entity entity, PromoteRefusalReason reason) {
  lastPromoteRefusalReason_ = reason;
  lastPromoteRefusalEntity_ = entity;
  switch (reason) {
    case PromoteRefusalReason::InvalidEntity: return PromoteResult{PromoteResult::InvalidEntity};
    case PromoteRefusalReason::LayerLimit: return PromoteResult{PromoteResult::LayerLimit};
    case PromoteRefusalReason::MemoryLimit: return PromoteResult{PromoteResult::MemoryLimit};
    case PromoteRefusalReason::DescendantPromoted:
      return PromoteResult{PromoteResult::DescendantPromoted};
    case PromoteRefusalReason::None: return PromoteResult{PromoteResult::OwningTilesRequired};
  }
  return PromoteResult{PromoteResult::OwningTilesRequired};
}

void CompositorController::clearTransientInteractionOwner(Entity entity) {
  if (exclusiveInteractionRoot_ == entity) {
    exclusiveInteractionRoot_ = entt::null;
  }
  if (selectedBucketDescendant_ == entity) {
    selectedBucketDescendant_ = entt::null;
  }
}

std::optional<CompositorController::PromoteResult> CompositorController::validatePromotionTarget(
    Registry& registry, Entity entity) {
  if (!registry.valid(entity) || !registry.all_of<components::ElementTypeComponent>(entity)) {
    return refusePromotion(entity, PromoteRefusalReason::InvalidEntity);
  }
  const auto* state = registry.ctx().find<components::RenderTreeState>();
  // Structural and selector edits can invalidate cached subtree ranges and style handles.
  if (state && state->hasBeenBuilt &&
      (state->needsFullRebuild || state->needsFullStyleRecompute || state->needsInstanceRebuild)) {
    return refusePromotion(entity, PromoteRefusalReason::None);
  }
  // A retained attribute write (for example `opacity`) restyles only the written subtree at the
  // next prepare and sets neither flag above, so pending style-dirty entities mean the same thing:
  // computed styles and instances are stale until the document is prepared again.
  if (state && state->hasBeenBuilt && HasPendingStyleWrite(registry)) {
    return refusePromotion(entity, PromoteRefusalReason::None);
  }
  return std::nullopt;
}

void CompositorController::prepareColdFilterOnlyPromotion(Registry& registry) {
  if (documentPrepared_ || config_.mandatoryHintScope != MandatoryHintScope::FilterOnly) {
    return;
  }
  ParseWarningSink warningSink;
  RendererUtils::prepareDocumentForRendering(document(), /*verbose=*/false, warningSink,
                                             renderer_.get().preparationScheduler());
  documentPrepared_ = true;
  if (registry.ctx().contains<components::RenderTreeState>()) {
    registry.ctx().get<components::RenderTreeState>().needsFullRebuild = false;
  }
  mandatoryDetector_.reconcile(registry);
  reconcileRenderTargetHints(registry);
  if (config_.complexityBucketing) {
    complexityBucketer_.reconcile(registry);
  }
  hintsScanned_ = true;
  const ResolveOptions resolveOptions{
      .enableInteractionHints = config_.autoPromoteInteractions,
      .enableAnimationHints = config_.autoPromoteAnimations,
      .enableComplexityBucketHints = config_.complexityBucketing,
  };
  resolveLayerAssignments(registry, resolveOptions);
  reconcileLayers(registry);
  refreshLayerMetadata();
}

std::optional<CompositorController::PromoteResult> CompositorController::classifyPromotionContext(
    Registry& registry, Entity entity, bool* suspendBucketAncestors) {
  const bool hasAssignedAncestor = HasAssignedAncestor(registry, entity);
  *suspendBucketAncestors = hasAssignedAncestor && HasOnlyBucketAssignedAncestors(registry, entity);
  const bool otherLiveInteraction =
      std::any_of(activeHints_.begin(), activeHints_.end(), [&](const auto& entry) {
        return entry.first != entity && !pendingDemotions_.contains(entry.first);
      });
  if (HasCompositingBreakingAncestor(registry, entity) ||
      mustStayInBackdropTile(registry, entity) ||
      (hasAssignedAncestor && !*suspendBucketAncestors) ||
      (*suspendBucketAncestors &&
       (otherLiveInteraction ||
        (selectedBucketDescendant_ != entt::null && selectedBucketDescendant_ != entity)))) {
    return refusePromotion(entity, PromoteRefusalReason::None);
  }
  return std::nullopt;
}

bool CompositorController::refreshExistingInteraction(Entity entity,
                                                      InteractionHint interactionKind) {
  auto activeHintIt = activeHints_.find(entity);
  if (activeHintIt == activeHints_.end()) {
    return false;
  }
  if (config_.autoPromoteInteractions) {
    const std::optional<InteractionHint> activeKind = activeHintIt->second.interactionKind();
    if (!activeKind.has_value() || *activeKind != interactionKind) {
      activeHintIt->second.setInteractionKind(interactionKind);
    }
  }
  lastPromoteRefusalReason_ = PromoteRefusalReason::None;
  lastPromoteRefusalEntity_ = entt::null;
  return true;
}

std::optional<CompositorController::PromoteResult> CompositorController::validateExclusiveParent(
    Registry& registry, Entity entity, bool* needsExclusiveLayer) {
  *needsExclusiveLayer = HasAssignedDescendant(registry, entity);
  if (!*needsExclusiveLayer) {
    return std::nullopt;
  }
  const bool anotherExclusiveLayer =
      exclusiveInteractionRoot_ != entt::null && exclusiveInteractionRoot_ != entity;
  const bool anotherLiveInteraction =
      std::any_of(activeHints_.begin(), activeHints_.end(), [&](const auto& entry) {
        return entry.first != entity && !pendingDemotions_.contains(entry.first);
      });
  if (!documentPrepared_ || anotherExclusiveLayer || anotherLiveInteraction ||
      !CanFlattenInteractionSubtree(registry, entity)) {
    return refusePromotion(entity, PromoteRefusalReason::DescendantPromoted);
  }
  return std::nullopt;
}

std::optional<CompositorController::PromoteResult>
CompositorController::validateFullInteractionBounds(Registry& registry, Entity entity) {
  if (!hasLastViewport_ || !hasLastSurfaceFromCanvas_) {
    return std::nullopt;
  }
  if (const auto reason =
          interactionRefusalForViewport(registry, entity, lastViewport_, lastSurfaceFromCanvas_)) {
    return refusePromotion(entity, *reason);
  }
  return std::nullopt;
}

std::optional<CompositorController::PromoteRefusalReason>
CompositorController::interactionRefusalForViewport(Registry& registry, Entity entity,
                                                    const RenderViewport& viewport,
                                                    const Transform2d& surfaceFromCanvas,
                                                    bool* filterCrossesCanvas) {
  if (filterCrossesCanvas != nullptr) {
    *filterCrossesCanvas = false;
  }
  const auto [firstEntity, lastEntity] = computeEntityRange(registry, entity);
  const LayerRasterGeometry geometry = ComputeLayerRasterGeometry(
      renderer(), registry, firstEntity, lastEntity, viewport, surfaceFromCanvas,
      /*retainFullInteractionBounds=*/true);
  if (FilterOutputCrossesCanvas(registry, entity, geometry, viewport)) {
    if (filterCrossesCanvas != nullptr) {
      *filterCrossesCanvas = true;
    }
    return PromoteRefusalReason::None;
  }
  if (InteractionRasterFitsBudget(geometry)) {
    return std::nullopt;
  }
  return geometry.interactionBoundsUnavailable ? PromoteRefusalReason::None
                                               : PromoteRefusalReason::MemoryLimit;
}

bool CompositorController::canKeepAffineFilterDragPreview(
    Entity entity, bool filterCrossesCanvas, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas) const {
  if (!filterCrossesCanvas) {
    return false;
  }
  const auto hint = activeHints_.find(entity);
  const CompositorLayer* layer = findLayer(entity);
  const Vector2i canvasSize = BitmapDimensionsForViewport(viewport);
  return hint != activeHints_.end() &&
         hint->second.interactionKind() == InteractionHint::ActiveDrag && layer != nullptr &&
         !layer->isDirty() && layer->hasRenderablePayload() &&
         !layer->canvasFromBitmap().isTranslation() && layer->payloadRaster().has_value() &&
         layer->payloadRaster()->canvasSize == canvasSize &&
         SameTransformNear(layer->payloadRaster()->surfaceFromCanvas, surfaceFromCanvas);
}

std::optional<CompositorController::PromoteRefusalReason>
CompositorController::interactionRefusalForFrame(Registry& registry, Entity entity,
                                                 const RenderViewport& viewport,
                                                 const Transform2d& surfaceFromCanvas) {
  if (!registry.valid(entity)) {
    return PromoteRefusalReason::InvalidEntity;
  }
  bool filterCrossesCanvas = false;
  const auto reason = interactionRefusalForViewport(registry, entity, viewport, surfaceFromCanvas,
                                                    &filterCrossesCanvas);
  if (canKeepAffineFilterDragPreview(entity, filterCrossesCanvas, viewport, surfaceFromCanvas)) {
    return std::nullopt;
  }
  return reason;
}

namespace {

uint8_t LayerClippedCanvasEdges(const CompositorLayer& layer) {
  return layer.payloadRaster().has_value() ? layer.payloadRaster()->clippedCanvasEdges
                                           : CompositorLayer::kClipEdgeNone;
}

bool TranslationRevealsClippedEdge(uint8_t clippedEdges, const Vector2d& translation) {
  constexpr double kEpsilon = 1e-6;
  return ((clippedEdges & CompositorLayer::kClipEdgeLeft) != 0 && translation.x > kEpsilon) ||
         ((clippedEdges & CompositorLayer::kClipEdgeTop) != 0 && translation.y > kEpsilon) ||
         ((clippedEdges & CompositorLayer::kClipEdgeRight) != 0 && translation.x < -kEpsilon) ||
         ((clippedEdges & CompositorLayer::kClipEdgeBottom) != 0 && translation.y < -kEpsilon);
}

bool CanReuseClippedOrFilteredMovedBounds(bool filtered, bool unclippedInteractionLayer,
                                          const Box2d& stampBounds, const Box2d& newBounds,
                                          const RenderViewport& viewport) {
  if (!filtered) {
    return PaddedBoundsMissCanvas(newBounds, kLayerEdgePaddingPx, viewport.size);
  }
  if (PaddedLayerBoundsCrossCanvas(newBounds, viewport)) {
    return false;
  }
  return unclippedInteractionLayer || !PaddedLayerBoundsCrossCanvas(stampBounds, viewport);
}

}  // namespace

bool CompositorController::canReuseTranslatedLayerForFastPath(
    Registry& registry, Entity entity, const CompositorLayer& layer,
    const components::RenderingInstanceComponent& instance, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas, const Transform2d& bitmapEntityFromEntity) const {
  const uint8_t clippedEdges = LayerClippedCanvasEdges(layer);
  const bool clipped = clippedEdges != CompositorLayer::kClipEdgeNone;
  const bool unclippedInteractionLayer = activeHints_.contains(entity) && !clipped;
  const bool filtered = instance.resolvedFilter.has_value();
  if (!filtered && !clipped) {
    return true;
  }
  if (!bitmapEntityFromEntity.isTranslation()) {
    return unclippedInteractionLayer;
  }
  if (!filtered &&
      !TranslationRevealsClippedEdge(clippedEdges, bitmapEntityFromEntity.translation())) {
    return true;
  }
  const Transform2d prevCanvasFromBitmap = layer.bitmapEntityFromWorldTransform()->inverse() *
                                           (instance.worldFromEntityTransform * surfaceFromCanvas);
  if (!prevCanvasFromBitmap.isTranslation()) {
    return unclippedInteractionLayer;
  }
  if (WithoutComposeTranslationResidue(bitmapEntityFromEntity).isIdentity() &&
      WithoutComposeTranslationResidue(prevCanvasFromBitmap).isIdentity()) {
    return true;
  }

  RendererDriver boundsDriver(renderer());
  const std::optional<Box2d> currentRicBounds = boundsDriver.computeEntityRangeBounds(
      registry, layer.firstEntity(), layer.lastEntity(), viewport, surfaceFromCanvas,
      RendererDriver::EntityRangeBoundsOptions{
          .clipToCanvas = false,
          .allowMaskSuperset = true,
      });
  if (!currentRicBounds.has_value()) {
    return false;
  }
  const Vector2d prevOffset = prevCanvasFromBitmap.translation();
  const Vector2d newOffset = bitmapEntityFromEntity.translation();
  const Box2d stampBounds(currentRicBounds->topLeft - prevOffset,
                          currentRicBounds->bottomRight - prevOffset);
  const Box2d newBounds(stampBounds.topLeft + newOffset, stampBounds.bottomRight + newOffset);
  return CanReuseClippedOrFilteredMovedBounds(filtered, unclippedInteractionLayer, stampBounds,
                                              newBounds, viewport);
}

namespace {

bool HasOnlySettledTransformFlags(uint16_t flags) {
  constexpr uint16_t kSettledTransformFlags =
      components::DirtyFlagsComponent::Layout | components::DirtyFlagsComponent::Transform |
      components::DirtyFlagsComponent::WorldTransform |
      components::DirtyFlagsComponent::RenderInstance | components::DirtyFlagsComponent::Paint;
  return flags != 0 && (flags & ~kSettledTransformFlags) == 0;
}

bool IsReusableSingleEntityLayer(const CompositorLayer* layer, Entity entity) {
  if (layer == nullptr || layer->firstEntity() != entity || layer->lastEntity() != entity) {
    return false;
  }
  return layer->hasRenderablePayload() && !layer->isDirty() &&
         layer->bitmapEntityFromWorldTransform().has_value();
}

bool HasFullRebuildRenderState(const components::RenderTreeState* renderState) {
  return renderState != nullptr &&
         (renderState->needsFullStyleRecompute || renderState->needsInstanceRebuild);
}

uint16_t ReadCombinedDirtyFlags(Registry& registry, const components::RenderTreeState* renderState,
                                Entity entity) {
  uint16_t flags = 0;
  if (const auto* liveDirty = registry.try_get<components::DirtyFlagsComponent>(entity)) {
    flags |= liveDirty->flags;
  }
  if (renderState != nullptr) {
    if (const auto it = renderState->unrenderedDirtyFlags.find(entity);
        it != renderState->unrenderedDirtyFlags.end()) {
      flags |= it->second;
    }
  }
  return flags;
}

void ClearUnrenderedRenderState(components::RenderTreeState* renderState) {
  if (renderState != nullptr) {
    renderState->hasUnrenderedChanges = false;
    renderState->unrenderedNeedsFullRebuild = false;
    renderState->unrenderedDirtyFlags.clear();
  }
}

void PruneEntityDirtyState(Registry& registry, components::RenderTreeState* renderState,
                           Entity entity) {
  registry.remove<components::DirtyFlagsComponent>(entity);
  if (renderState == nullptr) {
    return;
  }
  renderState->unrenderedDirtyFlags.erase(entity);
  if (renderState->unrenderedDirtyFlags.empty() && !renderState->unrenderedNeedsFullRebuild) {
    renderState->hasUnrenderedChanges = false;
  }
}

bool AnyEntityHasNonPositionFlags(Registry& registry,
                                  const components::RenderTreeState* renderState,
                                  const std::vector<Entity>& entities) {
  constexpr uint16_t kPositionOnlyFlags = components::DirtyFlagsComponent::Layout |
                                          components::DirtyFlagsComponent::Transform |
                                          components::DirtyFlagsComponent::WorldTransform |
                                          components::DirtyFlagsComponent::RenderInstance;
  for (const Entity entity : entities) {
    if ((ReadCombinedDirtyFlags(registry, renderState, entity) & ~kPositionOnlyFlags) != 0) {
      return true;
    }
  }
  return false;
}

bool MatchesComposedTranslation(const Transform2d& newCanvasFromBitmap,
                                const Transform2d& composedCanvasFromBitmap) {
  if (!newCanvasFromBitmap.isTranslation()) {
    return false;
  }
  const Transform2d composedCanvasFromNewCanvas =
      newCanvasFromBitmap.inverse() * composedCanvasFromBitmap;
  return composedCanvasFromNewCanvas.isTranslation() &&
         WithoutComposeTranslationResidue(composedCanvasFromNewCanvas).isIdentity();
}

bool LayerRangeHasResolvedFilter(Registry& registry, const CompositorLayer& layer) {
  if (!registry.valid(layer.firstEntity()) || !registry.valid(layer.lastEntity())) {
    return false;
  }
  RenderingInstanceView view(registry);
  while (!view.done() && view.currentEntity() != layer.firstEntity()) {
    view.advance();
  }
  while (!view.done()) {
    const Entity current = view.currentEntity();
    if (registry.get<components::RenderingInstanceComponent>(current).resolvedFilter.has_value()) {
      return true;
    }
    if (current == layer.lastEntity()) {
      break;
    }
    view.advance();
  }
  return false;
}

bool HasSettledPaintFlag(const components::DirtyFlagsComponent* dirty) {
  return dirty != nullptr && (dirty->flags & components::DirtyFlagsComponent::Paint) != 0;
}

bool HasOnlyAllowedFastPathFlags(const components::DirtyFlagsComponent* dirty, uint16_t mask) {
  return (dirty->flags & ~mask) == 0;
}

bool IsFastPathCandidateEntity(const Registry& registry, Entity entity,
                               const components::DirtyFlagsComponent* dirty, uint16_t mask) {
  return HasOnlyAllowedFastPathFlags(dirty, mask) &&
         registry.all_of<components::RenderingInstanceComponent>(entity);
}

bool CanReuseSettledPaintLayer(
    Registry& registry, const CompositorLayer& layer, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas, const Transform2d& bitmapEntityFromEntity,
    bool settledPaintDirty,
    const std::function<bool(Registry&, const CompositorLayer&, const RenderViewport&,
                             const Transform2d&, const Vector2d&)>& checkClipped) {
  if (!settledPaintDirty) {
    return true;
  }
  const Vector2d translation = bitmapEntityFromEntity.translation();
  if (!bitmapEntityFromEntity.isTranslation() ||
      !NearEquals(translation.x, std::round(translation.x)) ||
      !NearEquals(translation.y, std::round(translation.y)) ||
      LayerRangeHasResolvedFilter(registry, layer)) {
    return false;
  }
  return LayerClippedCanvasEdges(layer) == CompositorLayer::kClipEdgeNone ||
         checkClipped(registry, layer, viewport, surfaceFromCanvas,
                      bitmapEntityFromEntity.translation());
}

}  // namespace

bool CompositorController::isAlreadyComposedSettledLayerTransform(
    Registry& registry, Entity entity, uint16_t flags, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas) const {
  if (!HasOnlySettledTransformFlags(flags) || !registry.valid(entity) ||
      !registry.all_of<components::RenderingInstanceComponent>(entity)) {
    return false;
  }
  const CompositorLayer* layer = findLayer(entity);
  if (!IsReusableSingleEntityLayer(layer, entity)) {
    return false;
  }
  if (registry.get<components::RenderingInstanceComponent>(entity).resolvedFilter.has_value()) {
    return false;
  }

  const Transform2d currentCanvasFromEntity =
      CurrentWorldFromEntity(registry, entity) * surfaceFromCanvas;
  const Transform2d newCanvasFromBitmap =
      layer->bitmapEntityFromWorldTransform()->inverse() * currentCanvasFromEntity;
  if (!MatchesComposedTranslation(newCanvasFromBitmap, layer->canvasFromBitmap())) {
    return false;
  }
  if (WithoutComposeTranslationResidue(newCanvasFromBitmap).isIdentity()) {
    return true;
  }
  return canReuseTranslatedNonInteractionLayer(registry, *layer, viewport, surfaceFromCanvas,
                                               newCanvasFromBitmap.translation());
}

void CompositorController::pruneAlreadyComposedSettledTransforms(
    Registry& registry, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas,
    bool needsFullRebuild, std::vector<Entity>& dirtyEntitySnapshot,
    std::vector<Entity>& transformDirtyEntities, bool& hadUnrenderedChanges,
    bool& unrenderedNonPositionDirty) {
  auto* renderState = registry.ctx().find<components::RenderTreeState>();
  if (needsFullRebuild || HasFullRebuildRenderState(renderState) || dirtyEntitySnapshot.empty()) {
    return;
  }

  std::vector<Entity> remainingDirty;
  remainingDirty.reserve(dirtyEntitySnapshot.size());
  bool prunedAny = false;
  for (const Entity entity : dirtyEntitySnapshot) {
    const uint16_t flags = ReadCombinedDirtyFlags(registry, renderState, entity);
    if (isAlreadyComposedSettledLayerTransform(registry, entity, flags, viewport,
                                               surfaceFromCanvas)) {
      PruneEntityDirtyState(registry, renderState, entity);
      prunedAny = true;
    } else {
      remainingDirty.push_back(entity);
    }
  }
  if (!prunedAny) {
    return;
  }

  dirtyEntitySnapshot = std::move(remainingDirty);
  std::erase_if(transformDirtyEntities, [&](Entity entity) {
    return std::find(dirtyEntitySnapshot.begin(), dirtyEntitySnapshot.end(), entity) ==
           dirtyEntitySnapshot.end();
  });
  if (dirtyEntitySnapshot.empty()) {
    hadUnrenderedChanges = false;
    unrenderedNonPositionDirty = false;
    ClearUnrenderedRenderState(renderState);
  } else {
    hadUnrenderedChanges = renderState != nullptr && renderState->hasUnrenderedChanges;
    unrenderedNonPositionDirty =
        AnyEntityHasNonPositionFlags(registry, renderState, dirtyEntitySnapshot);
  }
}

bool CompositorController::canReuseTranslatedNonInteractionLayer(
    Registry& registry, const CompositorLayer& layer, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas, const Vector2d& translation) const {
  const auto& instance = registry.get<components::RenderingInstanceComponent>(layer.entity());
  const bool filtered = instance.resolvedFilter.has_value();
  const uint8_t clippedEdges = LayerClippedCanvasEdges(layer);
  if (!filtered && !TranslationRevealsClippedEdge(clippedEdges, translation)) {
    return true;
  }
  RendererDriver boundsDriver(renderer());
  const std::optional<Box2d> newBounds = boundsDriver.computeEntityRangeBounds(
      registry, layer.firstEntity(), layer.lastEntity(), viewport, surfaceFromCanvas,
      RendererDriver::EntityRangeBoundsOptions{
          .clipToCanvas = false,
          .allowMaskSuperset = true,
      });
  if (!newBounds.has_value()) {
    return false;
  }
  const Box2d stampBounds(newBounds->topLeft - translation, newBounds->bottomRight - translation);
  return CanReuseClippedOrFilteredMovedBounds(filtered, /*unclippedInteractionLayer=*/false,
                                              stampBounds, *newBounds, viewport);
}

void CompositorController::updateTranslatedLayerComposeTransforms(
    Registry& registry, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas) {
  for (auto& layer : layers_) {
    if (!layer.hasRenderablePayload() || !layer.bitmapEntityFromWorldTransform().has_value()) {
      continue;
    }
    if (!registry.valid(layer.entity()) ||
        !registry.all_of<components::RenderingInstanceComponent>(layer.entity())) {
      continue;
    }
    const auto& instance = registry.get<components::RenderingInstanceComponent>(layer.entity());
    const Transform2d& bitmapEntityFromWorldAtStamp = *layer.bitmapEntityFromWorldTransform();
    const Transform2d canvasFromBitmap = bitmapEntityFromWorldAtStamp.inverse() *
                                         (instance.worldFromEntityTransform * surfaceFromCanvas);
    if (!canvasFromBitmap.isTranslation()) {
      continue;
    }
    const Transform2d snappedCanvasFromBitmap = WithoutComposeTranslationResidue(canvasFromBitmap);
    const bool needsCanvasReuseCheck =
        LayerClippedCanvasEdges(layer) != CompositorLayer::kClipEdgeNone ||
        !activeHints_.contains(layer.entity());
    if (needsCanvasReuseCheck && !snappedCanvasFromBitmap.isIdentity() &&
        !canReuseTranslatedNonInteractionLayer(registry, layer, viewport, surfaceFromCanvas,
                                               snappedCanvasFromBitmap.translation())) {
      layer.markDirty();
      continue;
    }
    layer.setCanvasFromBitmap(snappedCanvasFromBitmap);
  }
}

bool CompositorController::hasDirtyFilteredInteraction(
    Registry& registry, const std::vector<Entity>& transformDirtyEntities) const {
  for (const auto& [entity, hint] : activeHints_) {
    if (std::ranges::find(transformDirtyEntities, entity) == transformDirtyEntities.end()) {
      continue;
    }
    const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
    if (instance != nullptr && instance->resolvedFilter.has_value()) {
      return true;
    }
  }
  return false;
}

bool CompositorController::hasDirtyMarkedInteraction(
    Registry& registry, const std::vector<Entity>& dirtyEntities) const {
  for (const auto& [entity, hint] : activeHints_) {
    if (std::ranges::find(dirtyEntities, entity) == dirtyEntities.end()) {
      continue;
    }
    const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
    if (instance != nullptr &&
        (instance->markerStart.has_value() || instance->markerMid.has_value() ||
         instance->markerEnd.has_value())) {
      return true;
    }
  }
  return false;
}

bool CompositorController::hasChangedInteraction(Registry& registry,
                                                 const std::vector<Entity>& dirtyEntities,
                                                 bool boundsMayHaveChanged) const {
  return boundsMayHaveChanged || hasDirtyMarkedInteraction(registry, dirtyEntities);
}

bool CompositorController::interactionBoundsMayHaveChanged(Registry& registry,
                                                           const std::vector<Entity>& dirtyEntities,
                                                           bool idsChanged,
                                                           bool renderTreeRebuilt) const {
  if (activeHints_.empty()) {
    return false;
  }
  // An `id` edit or a rebuilt render tree can retarget what any interaction entity references.
  if (idsChanged || renderTreeRebuilt) {
    return true;
  }
  // Any change beyond a position can change what an interaction entity draws: its own style,
  // paint, filter or geometry, or that of content it references, such as the target of a `<use>`.
  // A transform-only drag changes positions only, so it keeps its fast path.
  constexpr uint16_t kPositionFlags = components::DirtyFlagsComponent::Layout |
                                      components::DirtyFlagsComponent::Transform |
                                      components::DirtyFlagsComponent::WorldTransform |
                                      components::DirtyFlagsComponent::RenderInstance;
  return std::any_of(dirtyEntities.begin(), dirtyEntities.end(), [&](Entity entity) {
    const auto* dirty = registry.try_get<components::DirtyFlagsComponent>(entity);
    return dirty != nullptr && (dirty->flags & ~kPositionFlags) != 0;
  });
}

void CompositorController::clearCachedRefusalIfDocumentChanged(bool documentNeedsPrepare) {
  if (!documentNeedsPrepare) {
    return;
  }
  failedExclusiveInteractionRoot_ = entt::null;
  failedExclusiveCanvasSize_ = Vector2i::Zero();
}

void CompositorController::withdrawOutgrownAdmissions(Registry& registry,
                                                      const RenderViewport& viewport,
                                                      const Transform2d& surfaceFromCanvas,
                                                      const ResolveOptions& resolveOptions) {
  const CompositorLayer::AdmissionRaster raster{.canvasSize = BitmapDimensionsForViewport(viewport),
                                                .contentScale = ContentScale(surfaceFromCanvas)};
  std::vector<Entity> outgrown;
  for (CompositorLayer& layer : layers_) {
    if (layer.admissionRaster().has_value() && activeHints_.contains(layer.entity()) &&
        RasterOutgrows(raster, *layer.admissionRaster())) {
      layer.setAdmissionRaster(std::nullopt);
      outgrown.push_back(layer.entity());
    }
  }
  if (!outgrown.empty()) {
    // The raster change already marked every tile dirty; only the layer set changes here.
    for (const Entity entity : outgrown) {
      activeHints_.erase(entity);
      pendingDemotions_.erase(entity);
      clearTransientInteractionOwner(entity);
    }
    resolveLayerAssignments(registry, resolveOptions);
    reconcileLayers(registry);
  }
  static_cast<void>(
      withdrawMemoryGrownAdmissions(registry, viewport, surfaceFromCanvas, resolveOptions));
}

bool CompositorController::withdrawMemoryGrownAdmissions(Registry& registry,
                                                         const RenderViewport& viewport,
                                                         const Transform2d& surfaceFromCanvas,
                                                         const ResolveOptions& resolveOptions) {
  if (!retainedMemoryAtBudget()) {
    return false;
  }
  const CompositorLayer::AdmissionRaster raster{.canvasSize = BitmapDimensionsForViewport(viewport),
                                                .contentScale = ContentScale(surfaceFromCanvas)};
  const BitmapMemoryBreakdown breakdown = bitmapMemoryBreakdown();
  const size_t heapBitmapBytes = breakdown.segmentBitmapBytes + breakdown.layerBitmapBytes;
  const size_t retainedBytes =
      heapBitmapBytes + breakdown.segmentTextureBytes + breakdown.layerTextureBytes;

  std::vector<Entity> withdrawn;
  for (CompositorLayer& layer : layers_) {
    const bool eligible = layer.admissionRaster().has_value() &&
                          activeHints_.contains(layer.entity()) &&
                          !RasterOutgrows(raster, *layer.admissionRaster()) &&
                          RetainedMemoryExceedsSettledAdmission(*layer.admissionRaster(),
                                                                retainedBytes, heapBitmapBytes);
    if (eligible) {
      layer.markDirty();
      layer.setAdmissionRaster(std::nullopt);
      withdrawn.push_back(layer.entity());
    }
  }
  if (withdrawn.empty()) {
    return false;
  }
  for (const Entity entity : withdrawn) {
    activeHints_.erase(entity);
    pendingDemotions_.erase(entity);
    clearTransientInteractionOwner(entity);
    failedExclusiveInteractionRoot_ = entity;
    failedExclusiveCanvasSize_ = raster.canvasSize;
    failedExclusiveSurfaceFromCanvas_ = surfaceFromCanvas;
    failedInteractionRefusalReason_ = PromoteRefusalReason::MemoryLimit;
  }
  resolveLayerAssignments(registry, resolveOptions);
  reconcileLayers(registry);
  splitStaticLayersEntity_ = entt::null;
  splitStaticLayersViewport_ = Vector2i::Zero();
  return true;
}

void CompositorController::rasterizeAfterAdmissionWithdrawal(const RenderViewport& viewport,
                                                             const Transform2d& surfaceFromCanvas,
                                                             const Vector2i& currentCanvasSize) {
  for (auto& layer : layers_) {
    const bool immediateDragReuse = CanReuseImmediateDragLayer(layer, /*rootDirty=*/false);
    const bool needsRaster =
        (layer.isDirty() || layer.isImmediate() || !layer.hasRenderablePayload()) &&
        !immediateDragReuse;
    if (!needsRaster) {
      continue;
    }
    if (isCancelled()) {
      return;
    }
    rasterizeLayer(layer, viewport, surfaceFromCanvas);
    if (layer.isImmediate()) {
      lastRenderFrameStats_.immediateRasterizeMs += layer.lastRasterizeMs();
      ++lastRenderFrameStats_.immediateTileCount;
    } else {
      lastRenderFrameStats_.cachedRasterizeMs += layer.lastRasterizeMs();
      ++lastRenderFrameStats_.cachedTileCount;
    }
  }
  releaseLayerPayloadsOfAnotherRaster(currentCanvasSize, surfaceFromCanvas);
  if (isCancelled()) {
    return;
  }
  static_cast<void>(resyncSegmentsToLayerSet(currentCanvasSize, surfaceFromCanvas));
  static_cast<void>(rehydratePayloadlessSpansForInteraction());
  rasterizeDirtyStaticSegments(viewport, surfaceFromCanvas);
}

void CompositorController::updateSplitStaticLayersTarget(const Vector2i& currentCanvasSize) {
  uint32_t liveHints = 0;
  Entity liveDragCandidate = entt::null;
  for (const auto& [hintEntity, hint] : activeHints_) {
    if (pendingDemotions_.contains(hintEntity)) {
      continue;
    }
    ++liveHints;
    liveDragCandidate = hintEntity;
  }
  if (liveHints == 1 && findLayer(liveDragCandidate) != nullptr) {
    splitStaticLayersEntity_ = liveDragCandidate;
    splitStaticLayersViewport_ = currentCanvasSize;
  } else {
    splitStaticLayersEntity_ = entt::null;
    splitStaticLayersViewport_ = Vector2i::Zero();
  }
}

void CompositorController::recordSettledAdmissionMemory(const RenderViewport& viewport,
                                                        const Transform2d& surfaceFromCanvas) {
  if (isCancelled() || !hasCompleteTileSetForPresentation()) {
    return;
  }
  const CompositorLayer::AdmissionRaster raster{.canvasSize = BitmapDimensionsForViewport(viewport),
                                                .contentScale = ContentScale(surfaceFromCanvas)};
  const BitmapMemoryBreakdown breakdown = bitmapMemoryBreakdown();
  const size_t heapBitmapBytes = breakdown.segmentBitmapBytes + breakdown.layerBitmapBytes;
  const size_t retainedBytes =
      heapBitmapBytes + breakdown.segmentTextureBytes + breakdown.layerTextureBytes;

  for (CompositorLayer& layer : layers_) {
    const bool matchesRaster = layer.admissionRaster().has_value() &&
                               activeHints_.contains(layer.entity()) &&
                               SameAdmissionRaster(raster, *layer.admissionRaster());
    if (!matchesRaster) {
      continue;
    }
    CompositorLayer::AdmissionRaster updated = *layer.admissionRaster();
    updated.settledRetainedBytes = updated.settledRetainedBytes.has_value()
                                       ? std::min(*updated.settledRetainedBytes, retainedBytes)
                                       : retainedBytes;
    updated.settledHeapBitmapBytes =
        updated.settledHeapBitmapBytes.has_value()
            ? std::min(*updated.settledHeapBitmapBytes, heapBitmapBytes)
            : heapBitmapBytes;
    layer.setAdmissionRaster(updated);
  }
}

void CompositorController::finishFrameAfterStaticSegments(Registry& registry,
                                                          const RenderViewport& viewport,
                                                          const Transform2d& surfaceFromCanvas,
                                                          const ResolveOptions& resolveOptions,
                                                          const Vector2i& currentCanvasSize) {
  // INVARIANT: Recheck settled admissions after rasterizing; tiles that grew past the budget must
  // withdraw before composing so the frame stays consistent.
  if (!isCancelled() &&
      withdrawMemoryGrownAdmissions(registry, viewport, surfaceFromCanvas, resolveOptions)) {
    if (layers_.empty()) {
      renderAfterLastLayerRemoved(viewport, surfaceFromCanvas);
      return;
    }
    rasterizeAfterAdmissionWithdrawal(viewport, surfaceFromCanvas, currentCanvasSize);
    if (isCancelled()) {
      return;
    }
  }

  updateSplitStaticLayersTarget(currentCanvasSize);
  recordRetainedMemoryHighWater();
  if (config_.promotionPolicy == PromotionPolicy::DirectFirst) {
    evictForWorkingSetBudget(registry);
    recordRetainedMemoryHighWater();
  }

  {
    ZoneScopedN("Compositor::composeLayers");
    composeLayers(viewport, surfaceFromCanvas);
  }

  recordSettledAdmissionMemory(viewport, surfaceFromCanvas);
  recordRetainedMemoryHighWater();

  if (config_.verifyPixelIdentity) {
    verifyComposedPixelIdentity(viewport, surfaceFromCanvas);
  }
}

bool CompositorController::shouldRecheckInteractionHints(
    Registry& registry, bool firstViewport, bool surfaceChanged, bool viewportSizeChanged,
    const std::vector<Entity>& dirtyEntities, const std::vector<Entity>& transformDirtyEntities,
    bool boundsMayHaveChanged) const {
  if (skipInteractionBoundsRecheckForTesting_) {
    return false;
  }
  return firstViewport || surfaceChanged || viewportSizeChanged ||
         hasDirtyFilteredInteraction(registry, transformDirtyEntities) ||
         hasChangedInteraction(registry, dirtyEntities, boundsMayHaveChanged);
}

void CompositorController::dropOversizedInteractionHintsForViewport(
    Registry& registry, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas,
    bool firstViewport, bool surfaceChanged, bool viewportSizeChanged,
    const std::vector<Entity>& dirtyEntities, const std::vector<Entity>& transformDirtyEntities,
    bool boundsMayHaveChanged) {
  // A style edit can add unbounded marker geometry to an already-promoted shape, and an edit of
  // what an element draws or references (a `<use>` whose target stops resolving after an `href` or
  // `id` edit, or whose target stops drawing) can leave it with no bounds at all.
  if (!shouldRecheckInteractionHints(registry, firstViewport, surfaceChanged, viewportSizeChanged,
                                     dirtyEntities, transformDirtyEntities, boundsMayHaveChanged)) {
    return;
  }
  std::vector<std::pair<Entity, PromoteRefusalReason>> refused;
  for (const auto& [entity, hint] : activeHints_) {
    const auto reason = interactionRefusalForFrame(registry, entity, viewport, surfaceFromCanvas);
    if (reason.has_value()) {
      refused.emplace_back(entity, *reason);
    }
  }
  if (refused.empty()) {
    return;
  }
  for (const auto& [entity, reason] : refused) {
    // The same entity may retain a mandatory filter/clip layer after its interaction hint is
    // removed. Its selected full-object payload has a different raster clip than the owning
    // layer, so repaint it in this frame before publishing the restored topology.
    if (CompositorLayer* layer = findLayer(entity)) {
      layer->markDirty();
    }
    activeHints_.erase(entity);
    pendingDemotions_.erase(entity);
    clearTransientInteractionOwner(entity);
    if (reason == PromoteRefusalReason::MemoryLimit) {
      failedExclusiveInteractionRoot_ = entity;
      failedExclusiveCanvasSize_ = BitmapDimensionsForViewport(viewport);
      failedExclusiveSurfaceFromCanvas_ = surfaceFromCanvas;
      failedInteractionRefusalReason_ = reason;
    }
  }
  resolveLayerAssignments(registry);
  reconcileLayers(registry);
  markAllSegmentsDirty();
  splitStaticLayersEntity_ = entt::null;
  splitStaticLayersViewport_ = Vector2i::Zero();
}

namespace {

void ClearWorkingSetEvictionLatch(CompositorLayer& layer) {
  ImmediateLayerPlan plan = layer.immediatePlan();
  if (plan.budgetImmediate && !plan.budgetRejected) {
    plan.immediate = false;
    plan.budgetImmediate = false;
    plan.budgetCanvasSize = Vector2i::Zero();
    layer.setImmediatePlan(plan);
    layer.markDirty();
  }
}

void ClearSpanWorkingSetEvictionLatch(CompositorController::StaticSpanPlan& plan) {
  if (plan.budgetImmediate && !plan.budgetRejected) {
    plan.budgetImmediate = false;
    plan.budgetCanvasSize = Vector2i::Zero();
  }
}

}  // namespace

bool CompositorController::assignInteractionLayer(Registry& registry, Entity entity,
                                                  InteractionHint interactionKind,
                                                  bool needsExclusiveLayer,
                                                  bool suspendBucketAncestors) {
  if (needsExclusiveLayer) {
    exclusiveInteractionRoot_ = entity;
  }
  if (suspendBucketAncestors) {
    selectedBucketDescendant_ = entity;
  }
  ScopedCompositorHint hint =
      config_.autoPromoteInteractions
          ? ScopedCompositorHint::Interaction(registry, entity, interactionKind)
          : ScopedCompositorHint::Explicit(registry, entity);
  const auto [it, inserted] = activeHints_.try_emplace(entity, std::move(hint));
  UTILS_RELEASE_ASSERT(inserted);
  static_cast<void>(it);
  resolveLayerAssignments(registry);
  reconcileLayers(registry);
  const auto* assignment = registry.try_get<ComputedLayerAssignmentComponent>(entity);
  if (assignment != nullptr && assignment->layerId != 0) {
    retryEvictedSpansForInteraction_ = true;
    CompositorLayer* layer = findLayer(entity);
    if (layer != nullptr) {
      ClearWorkingSetEvictionLatch(*layer);
      if (hasLastViewport_ && hasLastSurfaceFromCanvas_) {
        layer->setAdmissionRaster(CompositorLayer::AdmissionRaster{
            .canvasSize = BitmapDimensionsForViewport(lastViewport_),
            .contentScale = ContentScale(lastSurfaceFromCanvas_)});
      }
    }
    return true;
  }
  activeHints_.erase(entity);
  clearTransientInteractionOwner(entity);
  resolveLayerAssignments(registry);
  reconcileLayers(registry);
  return false;
}

CompositorController::PromoteResult CompositorController::promoteEntity(
    Entity entity, InteractionHint interactionKind) {
  Registry& registry = document().registry();
  // A preparation below would do this after the entity was checked.
  components::NodeLifetimeCollector::CollectPutOff(registry);
  noteActiveDragPromote(entity, interactionKind);
  endOwningTilesDragUnlessContinuedBy(entity, interactionKind);
  if (const auto refusal = validatePromotionTarget(registry, entity)) {
    return *refusal;
  }
  if (failedExclusiveInteractionRoot_ != entt::null) {
    const Vector2i currentCanvas =
        hasLastViewport_ ? BitmapDimensionsForViewport(lastViewport_) : Vector2i::Zero();
    if (failedExclusiveInteractionRoot_ == entity && failedExclusiveCanvasSize_ == currentCanvas &&
        hasLastSurfaceFromCanvas_ &&
        SameTransformNear(failedExclusiveSurfaceFromCanvas_, lastSurfaceFromCanvas_)) {
      return refusePromotion(entity, failedInteractionRefusalReason_);
    }
    failedExclusiveInteractionRoot_ = entt::null;
    failedExclusiveCanvasSize_ = Vector2i::Zero();
  }

  // Filter-only mode needs resolved ancestor styles even on a cold editor selection.
  prepareColdFilterOnlyPromotion(registry);
  bool suspendBucketAncestors = false;
  if (const auto refusal = classifyPromotionContext(registry, entity, &suspendBucketAncestors)) {
    noteRefusedPromotion(entity, *refusal, interactionKind);
    return *refusal;
  }
  endOwningTilesDragOf(entity);

  // INVARIANT: Retry the evicted spans when this cancels a queued demotion. The working-set cap
  // applied again since then, and the layer that is reused below never asks for those spans.
  retryEvictedSpansForInteraction_ |= pendingDemotions_.erase(entity) > 0;
  // A selection hint can upgrade to ActiveDrag without dropping its retained tile.
  if (refreshExistingInteraction(entity, interactionKind)) {
    return PromoteResult{PromoteResult::PromotedLayer};
  }
  if (activeHints_.size() >= static_cast<size_t>(kMaxCompositorLayers)) {
    return refusePromotion(entity, PromoteRefusalReason::LayerLimit);
  }
  if (retainedMemoryAtBudget()) {
    return refusePromotion(entity, PromoteRefusalReason::MemoryLimit);
  }

  bool needsExclusiveLayer = false;
  if (const auto refusal = validateExclusiveParent(registry, entity, &needsExclusiveLayer)) {
    return *refusal;
  }
  if (const auto refusal = validateFullInteractionBounds(registry, entity)) {
    return *refusal;
  }
  if (!assignInteractionLayer(registry, entity, interactionKind, needsExclusiveLayer,
                              suspendBucketAncestors)) {
    return refusePromotion(entity, PromoteRefusalReason::DescendantPromoted);
  }

  // The preserving segment resync on the next frame retains every unaffected paint-order tile.
  lastPromoteRefusalReason_ = PromoteRefusalReason::None;
  lastPromoteRefusalEntity_ = entt::null;
  return PromoteResult{PromoteResult::PromotedLayer};
}

void CompositorController::demoteEntity(Entity entity) {
  // Layer-set hysteresis. Don't run the
  // resolver / reconcileLayers immediately; queue the demotion
  // against a frame counter and let the layer + hint linger.
  // `promoteEntity` for the same entity within the window cancels
  // the queued demotion and reuses the cached bitmap (no
  // `resyncSegmentsToLayerSet` churn). Once the counter expires,
  // `processPendingDemotions` runs the deferred cleanup in a batch.
  //
  // Only entities currently in `activeHints_` qualify. Mandatory-
  // detector hints / complexity-bucket hints live in separate maps
  // and aren't part of the explicit promote/demote API, so calling
  // `demoteEntity` for those is a silent no-op (matching the
  // pre-hysteresis behaviour, where the `activeHints_.find` miss was also
  // a no-op).
  endOwningTilesDragOf(entity);
  if (!activeHints_.contains(entity)) {
    return;
  }

  if (exclusiveInteractionRoot_ == entity || selectedBucketDescendant_ == entity) {
    // Keeping the parent through the normal 30-frame hysteresis would overlap a newly selected
    // child with its exclusive bitmap. Restore the descendants' mandatory assignments on the
    // target switch instead of keeping two views of the same pixels alive.
    exclusiveInteractionRoot_ = entt::null;
    selectedBucketDescendant_ = entt::null;
    activeHints_.erase(entity);
    pendingDemotions_.erase(entity);
    Registry& registry = document().registry();
    resolveLayerAssignments(registry);
    reconcileLayers(registry);
    splitStaticLayersEntity_ = entt::null;
    splitStaticLayersViewport_ = Vector2i::Zero();
    return;
  }

  // Hysteresis only makes sense for live entities that can be promoted again.
  // Detached entities must leave `activeHints_` immediately so stale
  // paint-order ranges cannot survive deletion.
  Registry& registry = document().registry();
  const Entity rootEntity = document().svgElement().unsafeEntityHandle().entity();
  if (!IsEntityInLiveTree(registry, entity, rootEntity)) {
    activeHints_.erase(entity);
    pendingDemotions_.erase(entity);
    if (splitStaticLayersEntity_ == entity) {
      splitStaticLayersEntity_ = entt::null;
      splitStaticLayersViewport_ = Vector2i::Zero();
    }
    return;
  }

  pendingDemotions_[entity] = kDemotionHysteresisFrames;

  // The split bg / drag / fg cache is keyed on the editor's current
  // drag entity. Even though the layer lives on through the hysteresis
  // window, the editor's view of "this entity is the drag target" is
  // over - clear `splitStaticLayersEntity_` so the next
  // `snapshotTilesForUpload` doesn't mark the about-to-be-demoted
  // layer with `isDragTarget=true`.
  splitStaticLayersEntity_ = entt::null;
  splitStaticLayersViewport_ = Vector2i::Zero();
}

void CompositorController::flushPendingDemotionsForTesting() {
  if (pendingDemotions_.empty()) {
    return;
  }
  // Drop the per-entry counters to zero so the next processing pass
  // expires all of them. We can't just `clear()` + erase from
  // `activeHints_` because the deferred resolver / reconcile work
  // still needs to run - push it through the normal path.
  for (auto& [entity, frames] : pendingDemotions_) {
    frames = 0;
  }
  processPendingDemotions(document().registry());
}

void CompositorController::processPendingDemotions(Registry& registry) {
  if (pendingDemotions_.empty()) {
    return;
  }

  std::vector<Entity> expired;
  for (auto it = pendingDemotions_.begin(); it != pendingDemotions_.end();) {
    if (it->second > 0) {
      --it->second;
      ++it;
    } else {
      expired.push_back(it->first);
      it = pendingDemotions_.erase(it);
    }
  }
  // Decrement-then-act: an entry minted this frame (count =
  // `kDemotionHysteresisFrames`) needs `kDemotionHysteresisFrames`
  // calls to this function before it fires. The `> 0` check above
  // means a fresh entry is decremented to `kDemotionHysteresisFrames
  // - 1` on the first call and only enters the `expired` bucket
  // when it would otherwise tick below zero.
  if (expired.empty()) {
    return;
  }

  for (Entity entity : expired) {
    activeHints_.erase(entity);
    if (exclusiveInteractionRoot_ == entity) {
      exclusiveInteractionRoot_ = entt::null;
    }
    if (selectedBucketDescendant_ == entity) {
      selectedBucketDescendant_ = entt::null;
    }
  }
  // Batch a single resolver + reconcile pass for all expirations
  // - the loop above might have removed several hints at once, and
  // running the resolver per-entity would N² the segment cache
  // rebuild. `resyncSegmentsToLayerSet` (called from
  // `renderFrame`'s normal flow later this tick) preserves every
  // segment whose boundary pair survived the layer removals.
  resolveLayerAssignments(registry);
  reconcileLayers(registry);
}

bool CompositorController::isUnsafeInteractionLayer(Registry& registry, Entity entity) const {
  if (!registry.valid(entity) || !registry.all_of<components::RenderingInstanceComponent>(entity)) {
    return true;
  }
  return HasCompositingBreakingAncestor(registry, entity) ||
         HasAssignedAncestor(registry, entity) || HasAssignedDescendant(registry, entity) ||
         LayerWouldBreakBlending(registry, entity, mandatoryDetector_.lastBackdropBlendDrawOrder());
}

bool CompositorController::dropUnsafeInteractionHints(Registry& registry) {
  std::vector<Entity> droppedEntities;
  droppedEntities.reserve(activeHints_.size());
  for (const auto& [entity, hint] : activeHints_) {
    (void)hint;
    if (isUnsafeInteractionLayer(registry, entity)) {
      droppedEntities.push_back(entity);
    }
  }

  if (droppedEntities.empty()) {
    return false;
  }

  for (const Entity entity : droppedEntities) {
    activeHints_.erase(entity);
    pendingDemotions_.erase(entity);
    clearTransientInteractionOwner(entity);
    if (splitStaticLayersEntity_ == entity) {
      splitStaticLayersEntity_ = entt::null;
      splitStaticLayersViewport_ = Vector2i::Zero();
    }
  }

  return true;
}

bool CompositorController::isActiveDragTarget(Entity entity) const {
  if (entity == entt::null || pendingDemotions_.contains(entity)) {
    return false;
  }

  const auto hintIt = activeHints_.find(entity);
  return hintIt != activeHints_.end() &&
         hintIt->second.interactionKind() == InteractionHint::ActiveDrag;
}

bool CompositorController::isPromoted(Entity entity) const {
  return activeHints_.contains(entity);
}

bool CompositorController::interactionLayersCover(const std::vector<Entity>& interactionLayerRoots,
                                                  const std::vector<Entity>& entities) const {
  Registry& registry = document().registry();
  return std::ranges::all_of(entities, [&](Entity entity) {
    Entity cursor = entity;
    while (cursor != entt::null && registry.valid(cursor)) {
      if (std::ranges::find(interactionLayerRoots, cursor) != interactionLayerRoots.end()) {
        return true;
      }
      const auto* tree = registry.try_get<donner::components::TreeComponent>(cursor);
      cursor = tree != nullptr ? tree->parent() : entt::null;
    }
    return false;
  });
}

void CompositorController::markPromotedLayerDirty(Entity entity) {
  CompositorLayer* layer = findLayer(entity);
  if (layer != nullptr) {
    layer->markDirty();
  }
}

Transform2d CompositorController::layerComposeOffset(Entity entity) const {
  const CompositorLayer* layer = findLayer(entity);
  return layer ? layer->canvasFromBitmap() : Transform2d();
}

FallbackReason CompositorController::fallbackReasonsOf(Entity entity) const {
  const CompositorLayer* layer = findLayer(entity);
  return layer ? layer->fallbackReasons() : FallbackReason::None;
}

void CompositorController::warmFirstFrameCaches(const RenderViewport& viewport,
                                                const Transform2d& surfaceFromCanvas) {
  if (!offscreenSupportKnown_) {
    // INVARIANT: Probe through the pool so the instance is reused below instead of torn down.
    if (auto probe = acquireOffscreen()) {
      recycleOffscreen(std::move(probe));
      offscreenSupported_ = true;
    }
    offscreenSupportKnown_ = true;
  }
  if (offscreenSupported_) {
    const Vector2i currentCanvasSize = BitmapDimensionsForViewport(viewport);
    {
      uint32_t liveHints = 0;
      Entity liveDragCandidate = entt::null;
      for (const auto& [hintEntity, hint] : activeHints_) {
        if (pendingDemotions_.contains(hintEntity)) {
          continue;
        }
        ++liveHints;
        liveDragCandidate = hintEntity;
      }
      if (liveHints == 1 && findLayer(liveDragCandidate) != nullptr) {
        splitStaticLayersEntity_ = liveDragCandidate;
        splitStaticLayersViewport_ = currentCanvasSize;
      }
    }
    {
      ZoneScopedN("Compositor::eagerWarmupRasterizeLayers");
      for (auto& layer : layers_) {
        if (isCancelled()) {
          return;
        }
        if (!layer.hasRenderablePayload()) {
          rasterizeLayer(layer, viewport, surfaceFromCanvas);
          if (layer.isImmediate()) {
            lastRenderFrameStats_.immediateRasterizeMs += layer.lastRasterizeMs();
            ++lastRenderFrameStats_.immediateTileCount;
          } else {
            lastRenderFrameStats_.cachedRasterizeMs += layer.lastRasterizeMs();
            ++lastRenderFrameStats_.cachedTileCount;
          }
        }
      }
    }
    if (isCancelled()) {
      return;
    }
    // INVARIANT: Seed segment slots through resync so staticSegmentBoundaries_ matches layers_.
    {
      ZoneScopedN("Compositor::resyncSegmentsToLayerSet (first)");
      resyncSegmentsToLayerSet(currentCanvasSize, surfaceFromCanvas);
    }
    if (isCancelled()) {
      return;
    }
    {
      ZoneScopedN("Compositor::rasterizeDirtyStaticSegments (first)");
      rasterizeDirtyStaticSegments(viewport, surfaceFromCanvas);
    }
    recordRetainedMemoryHighWater();
    finishDirectFirstWarmup();
  } else {
    offscreenSupportKnown_ = true;
  }
}

bool CompositorController::warmPendingFirstFrameCaches(CancellationToken& token) {
  if (!firstFrameWarmupPending_) {
    return true;
  }
  // Check cancellation BEFORE the first renderer_ dereference. The deferred
  // warmup can be dequeued concurrently with the owner tearing down the
  // renderer this controller is bound to (2026-08-11 linux CI SIGSEGV in this
  // frame, editor_control_session_tests: the lease-owned renderer died between
  // warmup dequeue and the offscreen-support probe); owners cancel the token
  // before teardown, so honoring it here closes the common window. The
  // structural fix - the compositor thread owning its renderer - is the
  // the single-canvas architecture ownership model.
  if (token.isCancelled()) {
    return false;
  }
  if (!hasLastViewport_ || !hasLastSurfaceFromCanvas_) {
    return false;
  }

  const components::StyleResourceBudget::OwnerScope styleScope(*styleWork_);
  lastRenderFrameStats_.firstFrameWarmupMs = 0.0;
  lastRenderFrameStats_.immediateRasterizeMs = 0.0;
  lastRenderFrameStats_.cachedRasterizeMs = 0.0;
  lastRenderFrameStats_.immediateTileCount = 0;
  lastRenderFrameStats_.cachedTileCount = 0;
  lastRenderFrameStats_.textureAllocationFailureCount = 0;
  lastRenderFrameStats_.composePayloadRefusalCount = 0;
  const auto warmupStart = std::chrono::steady_clock::now();
  cancelToken_.emplace(token);
  surfaceBudgetExhaustedThisFrame_ = false;
  tileAllocatedThisFrame_ = false;
  bytesBeforeFirstTile_.reset();
  mainFrameComposedThisFrame_ = false;
  flatFrameDrawnThisFrame_ = false;
  warmFirstFrameCaches(lastViewport_, lastSurfaceFromCanvas_);
  const bool completed = !token.isCancelled();
  cancelToken_.reset();
  lastRenderFrameStats_.firstFrameWarmupMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - warmupStart)
          .count();
  if (completed) {
    firstFrameWarmupPending_ = false;
  }
  return completed;
}

bool CompositorController::renderFrame(const RenderViewport& viewport, CancellationToken& token) {
  return renderFrame(viewport, token, Transform2d());
}

namespace {

std::uint8_t IdEditSelectorDependencies(const Registry& registry,
                                        const std::unordered_set<RcString>& changedIds) {
  std::uint8_t relations = 0;
  for (auto view = registry.view<const components::StylesheetComponent>(); auto entity : view) {
    const auto& sheet = view.get<const components::StylesheetComponent>(entity);
    if (!sheet.isCssType()) {
      continue;
    }
    const auto& summary = sheet.dependencySummary;
    if (summary.usesHas() || summary.usesAnyAttributeName()) {
      return components::SelectorDependency::kAll;
    }
    relations |= summary.attributeDependency("id");
    for (const RcString& id : changedIds) {
      relations |= summary.idDependency(id);
    }
  }
  return relations;
}

bool DocumentHasAnimationElements(const Registry& registry) {
  for (const auto& [entity, type] :
       registry.view<const components::ElementTypeComponent>().each()) {
    const ElementType elementType = type.type();
    if (elementType == ElementType::Animate || elementType == ElementType::AnimateMotion ||
        elementType == ElementType::AnimateTransform || elementType == ElementType::MPath ||
        elementType == ElementType::Set) {
      return true;
    }
  }
  return false;
}

void MarkChangedIdEntitiesForCompositor(Registry& registry,
                                        const std::unordered_set<Entity>& changedIdEntities,
                                        bool subjectStyleDependsOnId) {
  for (const Entity entity : changedIdEntities) {
    if (!registry.valid(entity)) {
      continue;
    }
    if (registry.all_of<components::RenderingInstanceComponent>(entity) ||
        subjectStyleDependsOnId) {
      registry.get_or_emplace<components::DirtyFlagsComponent>(entity).mark(
          components::DirtyFlagsComponent::Style | components::DirtyFlagsComponent::RenderInstance);
    }
  }
}

}  // namespace

void CompositorController::prepareIdEditsBeforeFrame(Registry& registry) {
  auto* state = registry.ctx().find<components::RenderTreeState>();
  if (state == nullptr || !state->hasChangedIds()) {
    return;
  }
  if (renderer().debugGeometryOverlay()) {
    // The debug geometry overlay renders one flat full-document frame and returns before
    // `consumeIdEdits`; clear pending id edits here so they do not leak into a later normal frame.
    state->clearChangedIds();
    return;
  }
  if (!state->hasBeenBuilt) {
    return;
  }
  if (state->tooManyChangedIds) {
    rootDirty_ = true;
    return;
  }
  const std::uint8_t selectorDeps = IdEditSelectorDependencies(registry, state->changedIds);
  if ((selectorDeps & ~components::SelectorDependency::Subject) != 0 ||
      DocumentHasAnimationElements(registry)) {
    rootDirty_ = true;
    return;
  }
  components::InvalidateIdRetargetedReferences(registry, state->changedIds);
  const bool subjectStyleDependsOnId =
      (selectorDeps & components::SelectorDependency::Subject) != 0;
  MarkChangedIdEntitiesForCompositor(registry, state->changedIdEntities, subjectStyleDependsOnId);
}

bool CompositorController::renderFrame(const RenderViewport& viewport, CancellationToken& token,
                                       const Transform2d& surfaceFromCanvas) {
  // Stash the token where the rasterize loops can poll it via
  // `isCancelled()`. The reference is active only for this render attempt.
  cancelToken_.emplace(token);
  prepareIdEditsBeforeFrame(document().registry());
  renderFrameImpl(viewport, surfaceFromCanvas);
  if (!token.isCancelled()) {
    recoverFailedExclusivePromotion();
  }
  // Report the final observed cancellation state, including cancellation during recovery or
  // after the diagnostic's last checkpoint. No cancelled result may claim a comparison.
  const bool cancelled = token.isCancelled();
  if (cancelled) {
    lastRenderFrameStats_.pixelIdentityVerification = PixelIdentityVerificationStatus::NotAttempted;
  }
  cancelToken_.reset();
  return !cancelled;
}

void CompositorController::renderFrame(const RenderViewport& viewport) {
  prepareIdEditsBeforeFrame(document().registry());
  renderFrameImpl(viewport, Transform2d());
  recoverFailedExclusivePromotion();
}

void CompositorController::renderFrame(const RenderViewport& viewport,
                                       const Transform2d& surfaceFromCanvas) {
  prepareIdEditsBeforeFrame(document().registry());
  renderFrameImpl(viewport, surfaceFromCanvas);
  recoverFailedExclusivePromotion();
}

bool CompositorController::rasterizeDirtyLayer(
    CompositorLayer& layer, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas,
    const std::vector<DirtyEntityInvalidation>& dirtyInvalidations) {
  if (tryPatchDirtyLayer(layer, viewport, surfaceFromCanvas, dirtyInvalidations)) {
    // A yield after installation can cancel the frame, but this tile is already complete.
    return true;
  }
  if (isCancelled() || lastRenderFrameStats_.textureAllocationFailureCount != 0) {
    return false;
  }
  const auto generation = layer.generation();
  rasterizeLayer(layer, viewport, surfaceFromCanvas);
  return layer.generation() != generation || !isCancelled();
}

bool CompositorController::tryPatchDirtyLayer(
    CompositorLayer& layer, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas,
    const std::vector<DirtyEntityInvalidation>& dirtyInvalidations) {
  if (dirtyInvalidations.size() != 1u) {
    return false;
  }
  const DirtyEntityInvalidation& invalidation = dirtyInvalidations.front();
  if (!invalidation.damageBoundsCanvas.has_value() ||
      std::ranges::find(invalidation.containingLayerEntitiesBeforePrepare, layer.entity()) ==
          invalidation.containingLayerEntitiesBeforePrepare.end()) {
    return false;
  }
  return rasterizeLayerDamage(layer, viewport, surfaceFromCanvas, *invalidation.damageBoundsCanvas);
}

namespace {
bool ShouldWarmFirstFrameCaches(PromotionPolicy policy, bool hasLayers, bool hasOwningTilesDrag) {
  return policy != PromotionPolicy::DirectFirst || hasLayers || hasOwningTilesDrag;
}
}  // namespace

void CompositorController::renderWithoutPromotedLayers(const RenderViewport& viewport,
                                                       const Transform2d& surfaceFromCanvas,
                                                       const ResolveOptions& resolveOptions,
                                                       bool needsLayerPlanning) {
  ZoneScopedN("Compositor::firstFrameEmptyLayersPath");
  Registry& registry = document().registry();
  const auto elapsedMsSince = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  };
  RendererDriver driver(renderer(), false, nullptr, styleWork_);
  {
    ZoneScopedN("Compositor::driver.draw (first-frame)");
    const auto firstFrameDrawStart = std::chrono::steady_clock::now();
    const bool completed = driver.drawInterruptibly(document(), viewport, surfaceFromCanvas,
                                                    [this]() { return isCancelled(); });
    lastRenderFrameStats_.firstFrameDrawMs = elapsedMsSince(firstFrameDrawStart);
    if (!completed) {
      mainRendererHasCachedFrame_ = false;
      return;
    }
  }
  mainRendererHasCachedFrame_ = true;
  noteFlatFrameDrawn();
  // INVARIANT: Clear needsFullRebuild after the first guarded draw so warmed caches persist.
  if (registry.ctx().contains<components::RenderTreeState>()) {
    registry.ctx().get<components::RenderTreeState>().needsFullRebuild = false;
  }
  staticSegments_.clear();
  staticSegmentStyleWorkIncomplete_.clear();
  staticSegmentTextures_.clear();
  staticSegmentOffsets_.clear();
  staticSegmentLastRasterizeMs_.clear();
  staticSpanPlans_.clear();
  staticSegmentsCanvas_ = Vector2i::Zero();
  hasStaticSegmentsSurfaceFromCanvas_ = false;
  staticSegmentsLayerCount_ = 0;
  splitStaticLayersEntity_ = entt::null;
  splitStaticLayersViewport_ = Vector2i::Zero();
  rootDirty_ = false;
  documentPrepared_ = true;

  if (shouldEnterDirectModeAfterFirstFrame(registry, viewport, surfaceFromCanvas)) {
    return;
  }
  directModeEmpty_ = false;

  // INVARIANT: Scan detectors once RICs exist so mandatory layers promote before warming caches.
  const auto firstFramePlanningStart = std::chrono::steady_clock::now();
  if (needsLayerPlanning) {
    ZoneScopedN("Compositor::firstFrameDetectorsAndWarmup");
    {
      ZoneScopedN("Compositor::mandatoryDetector.reconcile (first)");
      mandatoryDetector_.reconcile(registry);
      reconcileRenderTargetHints(registry);
    }
    if (config_.complexityBucketing) {
      ZoneScopedN("Compositor::complexityBucketer.reconcile (first)");
      complexityBucketer_.reconcile(registry);
    }
    hintsScanned_ = true;
    {
      ZoneScopedN("Compositor::resolver.resolve (first)");
      resolveLayerAssignments(registry, resolveOptions);
    }
    {
      ZoneScopedN("Compositor::reconcileLayers (first)");
      reconcileLayers(registry);
    }
    refreshLayerMetadata();
    lastRenderFrameStats_.firstFramePlanningMs = elapsedMsSince(firstFramePlanningStart);
  }

  // INVARIANT: Tile-only owners warm eagerly when layers_ empties so the root segment publishes.
  if (config_.deferFirstFrameWarmup && needsLayerPlanning) {
    firstFrameWarmupPending_ = true;
  } else if (!config_.deferFirstFrameWarmup) {
    if (ShouldWarmFirstFrameCaches(config_.promotionPolicy, !layers_.empty(),
                                   owningTilesDragTarget_ != entt::null)) {
      const auto firstFrameWarmupStart = std::chrono::steady_clock::now();
      warmFirstFrameCaches(viewport, surfaceFromCanvas);
      lastRenderFrameStats_.firstFrameWarmupMs = elapsedMsSince(firstFrameWarmupStart);
    }
  }
}

namespace {

bool QualifiesForRenderTargetHint(Registry& registry, Entity entity,
                                  std::vector<std::pair<int, int>>& drawnContent,
                                  bool& drawnContentComputed) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  if (instance == nullptr) {
    return false;
  }
  if (!drawnContentComputed) {
    drawnContent = DrawnContentDrawOrders(registry);
    drawnContentComputed = true;
  }
  // Mask, marker and pattern content reaches the frame only through the element that draws it,
  // and a child inside a compositing ancestor cannot be split out without changing output.
  return !InDrawOrderRanges(drawnContent, instance->drawOrder) &&
         !HasCompositingBreakingAncestor(registry, entity);
}

bool IsExclusiveLayerForEntity(
    const std::vector<CompositorLayer>& layers, const CompositorLayer& matchedLayer, Entity entity,
    const std::function<bool(const CompositorLayer&, Entity)>& contains) {
  for (const auto& other : layers) {
    if (&other != &matchedLayer && contains(other, entity)) {
      return false;
    }
  }
  return true;
}

bool IsPureContentFrameEntity(Registry& registry, Entity entity) {
  const auto* dirty = registry.try_get<components::DirtyFlagsComponent>(entity);
  if (dirty == nullptr) {
    return true;
  }
  // Restrict to bound render targets: animated images decode frames during preparation, and cleared
  // render targets must take the slow path so their animation hint is dropped.
  return dirty->flags == components::DirtyFlagsComponent::ContentFrame && registry.valid(entity) &&
         registry.all_of<components::RenderingInstanceComponent>(entity) &&
         registry.all_of<components::RenderTargetComponent>(entity);
}

void RecordFastPathOutcome(CompositorController::FastPathCounters& counters,
                           bool fastPathTakenThisFrame, bool hasDirtyOrRebuild,
                           bool maskedChildFailed) {
  if (fastPathTakenThisFrame) {
    ++counters.fastPathFrames;
  } else if (hasDirtyOrRebuild || maskedChildFailed) {
    ++counters.slowPathFramesWithDirty;
  }
}

}  // namespace

void CompositorController::rebuildRenderTargetHints(Registry& registry) {
  for (auto& [entity, hint] : renderTargetHints_) {
    hint.release();
  }
  renderTargetHints_.clear();
  reconcileRenderTargetHints(registry);
}

void CompositorController::reconcileRenderTargetHints(Registry& registry) {
  std::vector<std::pair<int, int>> drawnContent;
  bool drawnContentComputed = false;
  std::unordered_set<Entity> qualifying;
  for (Entity entity : registry.view<components::RenderTargetComponent>()) {
    if (QualifiesForRenderTargetHint(registry, entity, drawnContent, drawnContentComputed)) {
      qualifying.insert(entity);
    }
  }

  std::vector<Entity> stale;
  stale.reserve(renderTargetHints_.size());
  for (const auto& [entity, hint] : renderTargetHints_) {
    if (!registry.valid(entity) || !qualifying.contains(entity)) {
      stale.push_back(entity);
    }
  }
  for (Entity entity : stale) {
    renderTargetHints_.erase(entity);
  }
  for (Entity entity : qualifying) {
    if (!renderTargetHints_.contains(entity)) {
      renderTargetHints_.emplace(entity, ScopedCompositorHint::Animation(registry, entity));
    }
  }
}

bool CompositorController::tryContentFrameFastPath(Registry& registry,
                                                   const std::vector<Entity>& dirtyEntitySnapshot) {
  std::vector<CompositorLayer*> matchedLayers;
  matchedLayers.reserve(dirtyEntitySnapshot.size());
  const auto contains = [this](const CompositorLayer& layer, Entity entity) {
    return layerContainsEntity(layer, entity);
  };
  for (Entity entity : dirtyEntitySnapshot) {
    if (registry.try_get<components::DirtyFlagsComponent>(entity) == nullptr) {
      continue;
    }
    if (!IsPureContentFrameEntity(registry, entity)) {
      return false;
    }
    CompositorLayer* matchedLayer = findLayer(entity);
    if (matchedLayer == nullptr || matchedLayer->firstEntity() == entt::null ||
        matchedLayer->lastEntity() == entt::null ||
        !IsExclusiveLayerForEntity(layers_, *matchedLayer, entity, contains)) {
      return false;
    }
    matchedLayers.push_back(matchedLayer);
  }
  if (matchedLayers.empty()) {
    return false;
  }
  for (CompositorLayer* layer : matchedLayers) {
    layer->markDirty();
  }
  registry.clear<components::DirtyFlagsComponent>();
  return true;
}

void CompositorController::renderAfterLastLayerRemoved(const RenderViewport& viewport,
                                                       const Transform2d& surfaceFromCanvas) {
  ZoneScopedN("Compositor::emptyLayerSetAfterPrepare");
  RendererDriver driver(renderer(), false, nullptr, styleWork_);
  if (!driver.drawInterruptibly(document(), viewport, surfaceFromCanvas,
                                [this]() { return isCancelled(); })) {
    mainRendererHasCachedFrame_ = false;
    return;
  }
  noteFlatFrameDrawn();
  staticSegments_.clear();
  staticSegmentStyleWorkIncomplete_.clear();
  staticSegmentTextures_.clear();
  staticSegmentBoundaries_.clear();
  staticSegmentDirty_.clear();
  staticSegmentOffsets_.clear();
  staticSegmentLastRasterizeMs_.clear();
  staticSpanPlans_.clear();
  staticSegmentsCanvas_ = Vector2i::Zero();
  hasStaticSegmentsSurfaceFromCanvas_ = false;
  staticSegmentsLayerCount_ = 0;
  splitStaticLayersEntity_ = entt::null;
  splitStaticLayersViewport_ = Vector2i::Zero();
  rootDirty_ = false;
  mainRendererHasCachedFrame_ = true;
  if (!config_.deferFirstFrameWarmup) {
    const auto emptyLayerWarmupStart = std::chrono::steady_clock::now();
    warmFirstFrameCaches(viewport, surfaceFromCanvas);
    lastRenderFrameStats_.firstFrameWarmupMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                  emptyLayerWarmupStart)
            .count();
  }
}

void CompositorController::renderFrameImpl(const RenderViewport& viewport,
                                           const Transform2d& surfaceFromCanvas) {
  ZoneScopedN("Compositor::renderFrame");
  const components::StyleResourceBudget::OwnerScope styleScope(*styleWork_);
  const ScopedFrameResourceBudget frameResourceBudget(renderer());
  // INVARIANT: the layers and segments of a frame share one clip bitmap decode limit.
  const components::ScopedClipBitmapDecodeEpoch clipBitmapDecodeEpoch(
      document().registry().ctx().get<components::DocumentResourceFamilyContext>().budget);
  // INVARIANT: The frame keeps entities across several preparations, so none is freed until it
  // ends.
  components::NodeLifetimeCollector::CollectPutOff(document().registry());
  const DetachedNodeCollectionDeferral collectionDeferral =
      document().handle()->deferDetachedNodeCollection();
  firstFrameWarmupPending_ = false;
  {
    RenderFrameStats fresh;
    fresh.offscreenCreateTotal = lastRenderFrameStats_.offscreenCreateTotal;
    fresh.offscreenRecycleTotal = lastRenderFrameStats_.offscreenRecycleTotal;
    fresh.textureAllocationFailureTotal = lastRenderFrameStats_.textureAllocationFailureTotal;
    fresh.composePayloadRefusalTotal = lastRenderFrameStats_.composePayloadRefusalTotal;
    fresh.peakRetainedBytes = peakRetainedBytes_;
    fresh.evictionTotal = evictionTotal_;
    lastRenderFrameStats_ = fresh;
  }
  surfaceBudgetExhaustedThisFrame_ = false;
  tileAllocatedThisFrame_ = false;
  bytesBeforeFirstTile_.reset();
  mainFrameComposedThisFrame_ = false;
  flatFrameDrawnThisFrame_ = false;
  composedStyleWorkIncomplete_ = false;
  const bool singleActiveDragThisFrame = activeDragPromotesSinceFrame_.size() <= 1;
  owningTilesDragHeldThisFrame_ = activeDragPromotesContinueOwningTilesDrag();
  activeDragPromotesSinceFrame_.clear();
  const auto elapsedMsSince = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  };

  // INVARIANT: The geometry overlay shows the triangles of the whole frame, so it is drawn as one
  // flat frame. Retained tiles would crop the triangles or cover them.
  if (renderer().debugGeometryOverlay()) {
    if (!activeHints_.empty() || !layers_.empty() || !staticSegments_.empty() ||
        firstFrameWarmupPending_) {
      resetAllLayers();
    }
    firstFrameWarmupPending_ = false;
    lastViewport_ = viewport;
    hasLastViewport_ = true;
    lastSurfaceFromCanvas_ = surfaceFromCanvas;
    hasLastSurfaceFromCanvas_ = true;

    RendererDriver driver(renderer(), false, nullptr, styleWork_);
    const auto drawStart = std::chrono::steady_clock::now();
    const bool drawCompleted = driver.drawInterruptibly(document(), viewport, surfaceFromCanvas,
                                                        [this]() { return isCancelled(); });
    lastRenderFrameStats_.firstFrameDrawMs = elapsedMsSince(drawStart);
    if (!drawCompleted) {
      mainRendererHasCachedFrame_ = false;
      return;
    }
    mainRendererHasCachedFrame_ = true;
    return;
  }

  const bool surfaceChanged =
      hasLastSurfaceFromCanvas_ && !SameTransformNear(lastSurfaceFromCanvas_, surfaceFromCanvas);
  const bool viewportSizeChanged = hasLastViewport_ && BitmapDimensionsForViewport(lastViewport_) !=
                                                           BitmapDimensionsForViewport(viewport);
  const bool firstViewport = !hasLastViewport_;
  if (surfaceChanged || viewportSizeChanged) {
    for (auto& layer : layers_) {
      layer.markDirty();
    }
    markAllSegmentsDirty();
    splitStaticLayersEntity_ = entt::null;
    splitStaticLayersViewport_ = Vector2i::Zero();
  }
  lastViewport_ = viewport;
  hasLastViewport_ = true;
  lastSurfaceFromCanvas_ = surfaceFromCanvas;
  hasLastSurfaceFromCanvas_ = true;
  Registry& registry = document().registry();

  // INVARIANT: Runs before the dirty snapshot, so that the segments of an expired layer are rebuilt
  // in this frame.
  processPendingDemotions(registry);

  // INVARIANT: The snapshot is taken before the preparation, which clears `DirtyFlagsComponent`.
  std::vector<Entity> dirtyEntitySnapshot;
  std::vector<Entity> transformDirtyEntities;
  components::InvalidateReferenceDependents(registry);
  {
    auto dirtyView = registry.view<components::DirtyFlagsComponent>();
    for (const Entity entity : dirtyView) {
      const auto& dirty = dirtyView.get<components::DirtyFlagsComponent>(entity);
      if (dirty.flags != components::DirtyFlagsComponent::Flags::None) {
        dirtyEntitySnapshot.push_back(entity);
        if ((dirty.flags & (components::DirtyFlagsComponent::Transform |
                            components::DirtyFlagsComponent::WorldTransform)) != 0) {
          transformDirtyEntities.push_back(entity);
        }
      }
    }
  }
  UnrenderedChangeSummary unrendered =
      CollectUnrenderedChanges(registry, dirtyEntitySnapshot, transformDirtyEntities);
  const bool needsFullRebuild = NeedsFullRebuildForFrame(registry, unrendered);
  pruneAlreadyComposedSettledTransforms(
      registry, viewport, surfaceFromCanvas, needsFullRebuild, dirtyEntitySnapshot,
      transformDirtyEntities, unrendered.hadUnrenderedChanges, unrendered.nonPositionDirty);
  // INVARIANT: Consumed before the early returns below, so an `id` edit is not left pending.
  const bool idsChanged = consumeIdEdits(registry);
  // INVARIANT: Read before the preparation clears the dirty flags.
  const bool interactionBoundsMayChange =
      unrendered.nonPositionDirty ||
      interactionBoundsMayHaveChanged(registry, dirtyEntitySnapshot, idsChanged, needsFullRebuild);
  bool documentDirty =
      !IsFrameCleanBeforePrepare(dirtyEntitySnapshot, needsFullRebuild, unrendered);

  if (!documentDirty) {
    ++fastPathCounters_.noDirtyFrames;
  }
  bool fastPathTakenThisFrame = false;
  MaskedChildOutcome maskedChildOutcome = MaskedChildOutcome::None;
  std::optional<DirtyEntityInvalidation> patchedChild;
  if (CanAttemptPrePrepareFastPath(documentPrepared_, needsFullRebuild, unrendered,
                                   dirtyEntitySnapshot, hintsScanned_) &&
      tryContentFrameFastPath(registry, dirtyEntitySnapshot)) {
    documentDirty = false;
    fastPathTakenThisFrame = true;
    dirtyEntitySnapshot.clear();
  } else if (CanAttemptPrePrepareFastPath(documentPrepared_, needsFullRebuild, unrendered,
                                          dirtyEntitySnapshot, hintsScanned_)) {
    constexpr uint16_t kTransformOnlyMask = components::DirtyFlagsComponent::Layout |
                                            components::DirtyFlagsComponent::Transform |
                                            components::DirtyFlagsComponent::WorldTransform |
                                            components::DirtyFlagsComponent::RenderInstance;
    constexpr uint16_t kSettledTransformMask =
        kTransformOnlyMask | components::DirtyFlagsComponent::Paint;

    // INVARIANT: Every dirty entity is checked before any state changes. If one fails, the full
    // preparation starts from unchanged state.
    std::vector<FastPathResolution> resolutions;
    resolutions.reserve(dirtyEntitySnapshot.size());

    std::optional<MaskedChildResolution> maskedChild;

    bool eligible = true;
    const auto hasResolutionForEntity = [&resolutions](Entity entity) {
      return std::any_of(
          resolutions.begin(), resolutions.end(),
          [entity](const FastPathResolution& resolution) { return resolution.entity == entity; });
    };
    const auto appendLayerResolution = [&](Entity entity, CompositorLayer* matchedLayer,
                                           bool settledPaintDirty) {
      if (!registry.all_of<components::RenderingInstanceComponent>(entity) ||
          matchedLayer == nullptr || !matchedLayer->hasRenderablePayload() ||
          !matchedLayer->bitmapEntityFromWorldTransform().has_value()) {
        return false;
      }

      const Transform2d newWorldFromEntity = CurrentWorldFromEntity(registry, entity);
      // INVARIANT: The inverse of the stamped transform comes first. In the other order, the bitmap
      // of a scaled element moves by the drag distance divided by the scale.
      const Transform2d bitmapEntityFromEntity =
          matchedLayer->bitmapEntityFromWorldTransform()->inverse() *
          (newWorldFromEntity * surfaceFromCanvas);
      if (!CanReuseSettledPaintLayer(
              registry, *matchedLayer, viewport, surfaceFromCanvas, bitmapEntityFromEntity,
              settledPaintDirty,
              [this](Registry& reg, const CompositorLayer& layer, const RenderViewport& vp,
                     const Transform2d& surfaceFromCanvas, const Vector2d& trans) {
                return canReuseTranslatedNonInteractionLayer(reg, layer, vp, surfaceFromCanvas,
                                                             trans);
              })) {
        return false;
      }
      const auto& instance = registry.get<components::RenderingInstanceComponent>(entity);
      if (!canReuseTranslatedLayerForFastPath(registry, entity, *matchedLayer, instance, viewport,
                                              surfaceFromCanvas, bitmapEntityFromEntity)) {
        return false;
      }

      const bool isSubtree =
          matchedLayer->firstEntity() != entity || matchedLayer->lastEntity() != entity;

      resolutions.push_back(FastPathResolution{
          .entity = entity,
          .layer = matchedLayer,
          .newWorldFromEntity = newWorldFromEntity,
          .bitmapEntityFromEntity = bitmapEntityFromEntity,
          .isSubtree = isSubtree,
      });
      return true;
    };
    for (Entity e : dirtyEntitySnapshot) {
      const auto* dirty = registry.try_get<components::DirtyFlagsComponent>(e);
      if (dirty == nullptr) {
        continue;
      }
      if (!IsFastPathCandidateEntity(registry, e, dirty, kSettledTransformMask)) {
        eligible = false;
        break;
      }
      const bool settledPaintDirty = HasSettledPaintFlag(dirty);
      if (hasResolutionForEntity(e)) {
        continue;
      }

      CompositorLayer* matchedLayer = nullptr;
      for (auto& layer : layers_) {
        if (layer.entity() == e) {
          matchedLayer = &layer;
          break;
        }
      }
      if (matchedLayer == nullptr) {
        // INVARIANT: The bitmap of an owner carries a child only when the owner itself moved. For a
        // child edited on its own, moving that bitmap would move its siblings, and keeping it would
        // freeze the child.
        if (claimDirtyDescendant(e, dirtyEntitySnapshot, maskedChild, patchedChild,
                                 singleActiveDragThisFrame, viewport, surfaceFromCanvas,
                                 kSettledTransformMask)) {
          continue;
        }
        eligible = false;
        break;
      }
      if (!appendLayerResolution(e, matchedLayer, settledPaintDirty)) {
        eligible = false;
        break;
      }

      if (matchedLayer->firstEntity() != e || matchedLayer->lastEntity() != e) {
        for (auto& other : layers_) {
          if (&other == matchedLayer || hasResolutionForEntity(other.entity())) {
            continue;
          }
          if (!IsDomDescendantOf(registry, other.entity(), e)) {
            continue;
          }
          // INVARIANT: Promoted descendants have bitmaps of their own, which must move with the
          // subtree.
          if (!appendLayerResolution(other.entity(), &other, false)) {
            eligible = false;
            break;
          }
        }
      }
      if (!eligible) {
        break;
      }
    }
    if (maskedChildOwnerHasMovingLayer(maskedChild, resolutions)) {
      eligible = false;
    }

    if (eligible) {
      std::stable_sort(resolutions.begin(), resolutions.end(),
                       [&registry](const FastPathResolution& a, const FastPathResolution& b) {
                         if (IsDomDescendantOf(registry, b.entity, a.entity)) {
                           return true;
                         }
                         if (IsDomDescendantOf(registry, a.entity, b.entity)) {
                           return false;
                         }
                         return false;
                       });
      std::vector<Entity> unhandledDirtyEntities;
      unhandledDirtyEntities.reserve(resolutions.size());
      for (const auto& res : resolutions) {
        auto& instance = registry.get<components::RenderingInstanceComponent>(res.entity);
        // INVARIANT: Descendants take only the change of this frame. The bitmap transform counts
        // from the last raster and would move them again.
        const Transform2d worldFromPreviousWorld =
            instance.worldFromEntityTransform.inverse() * res.newWorldFromEntity;
        instance.worldFromEntityTransform = res.newWorldFromEntity;

        // INVARIANT: Rotation and scale also reuse the bitmap. A raster in every frame resets this
        // transform, and the shape then lags behind the overlay.
        res.layer->setCanvasFromBitmap(res.bitmapEntityFromEntity);
        if (res.isSubtree) {
          // INVARIANT: Needed for every kind of change. The dirty flags are cleared below, so
          // nothing else updates the descendants before the layer is drawn again.
          propagateFastPathDeltaToSubtree(registry, res.entity, worldFromPreviousWorld);
        }
      }
      maskedChildOutcome = applyMaskedChildDrag(registry, maskedChild, viewport, surfaceFromCanvas);
      restampPatchedChild(registry, patchedChild);
      // INVARIANT: This path skips the preparation, which normally clears these flags.
      registry.clear<components::DirtyFlagsComponent>();
      documentDirty = false;
      fastPathTakenThisFrame =
          unhandledDirtyEntities.empty() && maskedChildOutcome != MaskedChildOutcome::Failed;
      dirtyEntitySnapshot = std::move(unhandledDirtyEntities);
    }
  }
  finishMaskedChildDragFrame(maskedChildOutcome);
  RecordFastPathOutcome(fastPathCounters_, fastPathTakenThisFrame,
                        !dirtyEntitySnapshot.empty() || needsFullRebuild,
                        maskedChildOutcome == MaskedChildOutcome::Failed);
  const std::vector<DirtyEntityInvalidation> dirtyInvalidationSnapshot =
      dirtyInvalidationsForFrame(std::move(patchedChild), dirtyEntitySnapshot);

  // INVARIANT: The detectors need current render instances. On a dirty document these are missing
  // or stale until the preparation, and a live mandatory layer could be dropped.
  const bool deferDetectorsToPostPrepare = documentDirty;
  const ResolveOptions resolveOptions{
      .enableInteractionHints = config_.autoPromoteInteractions,
      .enableAnimationHints = config_.autoPromoteAnimations,
      .enableComplexityBucketHints = config_.complexityBucketing,
  };
  {
    ZoneScopedN("Compositor::resolver.resolve");
    resolveLayerAssignments(registry, resolveOptions);
  }
  {
    ZoneScopedN("Compositor::reconcileLayers");
    reconcileLayers(registry);
  }
  // INVARIANT: An edit does not set this here. consumeDirtyFlags() marks only the layers that the
  // edit affects, so the other layers keep their bitmaps.
  if (needsFullRebuild) {
    rootDirty_ = true;
  }
  // INVARIANT: An edit can lower memory use or change bounds, so a cached refusal is cleared before
  // the early return below.
  bool documentNeedsPrepare = !documentPrepared_ || documentDirty || rootDirty_;
  clearCachedRefusalIfDocumentChanged(documentNeedsPrepare);

  bool preparedThisFrame = false;
  if (tryPrepareDirectFirstFrame(registry, viewport, surfaceFromCanvas, &documentNeedsPrepare,
                                 &preparedThisFrame)) {
    return;
  }

  if (layers_.empty()) {
    renderWithoutPromotedLayers(viewport, surfaceFromCanvas, resolveOptions,
                                !hintsScanned_ || deferDetectorsToPostPrepare);
    return;
  }

  if (documentNeedsPrepare) {
    ZoneScopedN("Compositor::prepareDocumentPath");
    prepareDocumentIfNeeded(registry, preparedThisFrame);

    if (!hintsScanned_ || deferDetectorsToPostPrepare) {
      ZoneScopedN("Compositor::detectorsAfterFirstPrepare");
      mandatoryDetector_.reconcile(registry);
      reconcileRenderTargetHints(registry);
      if (config_.complexityBucketing) {
        complexityBucketer_.reconcile(registry);
      }
      hintsScanned_ = true;
      resolveLayerAssignments(registry, resolveOptions);
      reconcileLayers(registry);
    }
    if (dropUnsafeInteractionHints(registry)) {
      resolveLayerAssignments(registry, resolveOptions);
      reconcileLayers(registry);
      markAllSegmentsDirty();
    }
  }

  withdrawOutgrownAdmissions(registry, viewport, surfaceFromCanvas, resolveOptions);
  // INVARIANT: The promotion was checked against the previous raster. Check again at this zoom
  // before any tile is allocated.
  dropOversizedInteractionHintsForViewport(registry, viewport, surfaceFromCanvas, firstViewport,
                                           surfaceChanged, viewportSizeChanged, dirtyEntitySnapshot,
                                           transformDirtyEntities, interactionBoundsMayChange);

  if (layers_.empty()) {
    renderAfterLastLayerRemoved(viewport, surfaceFromCanvas);
    return;
  }

  // INVARIANT: A moved parent also moves the promoted layers inside it, which are not in the dirty
  // snapshot. Without this update their bitmaps stay at the old position.
  updateTranslatedLayerComposeTransforms(registry, viewport, surfaceFromCanvas);

  if (!offscreenSupportKnown_) {
    if (auto probe = acquireOffscreen()) {
      recycleOffscreen(std::move(probe));
      offscreenSupported_ = true;
    }
    offscreenSupportKnown_ = true;
  }

  if (!offscreenSupported_) {
    RendererDriver driver(renderer(), false, nullptr, styleWork_);
    driver.draw(document(), viewport, surfaceFromCanvas);
    noteFlatFrameDrawn();
    rootDirty_ = false;
    return;
  }

  {
    ZoneScopedN("Compositor::consumeDirtyFlags");
    consumeDirtyFlags(dirtyInvalidationSnapshot);
  }

  const Vector2i currentCanvasSize = BitmapDimensionsForViewport(viewport);
  {
    uint32_t liveHints = 0;
    Entity liveDragCandidate = entt::null;
    for (const auto& [hintEntity, hint] : activeHints_) {
      if (pendingDemotions_.contains(hintEntity)) {
        continue;
      }
      ++liveHints;
      liveDragCandidate = hintEntity;
    }
    if (liveHints == 1 && findLayer(liveDragCandidate) != nullptr) {
      splitStaticLayersEntity_ = liveDragCandidate;
      splitStaticLayersViewport_ = currentCanvasSize;
    }
  }

  {
    ZoneScopedN("Compositor::rasterizeDirtyLayersLoop");
    for (auto& layer : layers_) {
      // INVARIANT: A clean layer keeps its bitmap during a drag, for every kind of transform. A new
      // raster resets the transform to identity, and the shape then lags behind the overlay.
      const bool immediateDragReuse = CanReuseImmediateDragLayer(layer, rootDirty_);
      const bool needsRaster =
          (layer.isDirty() || layer.isImmediate() || !layer.hasRenderablePayload() || rootDirty_) &&
          !immediateDragReuse;
      if (needsRaster) {
        // INVARIANT: Return here. The later steps would compose a partly drawn set of layers.
        // Layers that are not drawn stay dirty for the next frame.
        if (isCancelled()) {
          return;
        }
        if (!rasterizeDirtyLayer(layer, viewport, surfaceFromCanvas, dirtyInvalidationSnapshot)) {
          return;
        }
        if (layer.isImmediate()) {
          lastRenderFrameStats_.immediateRasterizeMs += layer.lastRasterizeMs();
          ++lastRenderFrameStats_.immediateTileCount;
        } else {
          lastRenderFrameStats_.cachedRasterizeMs += layer.lastRasterizeMs();
          ++lastRenderFrameStats_.cachedTileCount;
        }
      }
    }
  }
  releaseLayerPayloadsOfAnotherRaster(currentCanvasSize, surfaceFromCanvas);

  // INVARIANT: Keep the cached bitmap of every segment whose boundaries did not change. Starting a
  // drag splits only the segment around the target, so its first frame redraws one segment instead
  // of the document. `rootDirty_` means that no cached state can be trusted, as after a rebuild of
  // the whole render tree, so it drops every segment.
  if (rootDirty_) {
    staticSegments_.clear();
    staticSegmentStyleWorkIncomplete_.clear();
    staticSegmentTextures_.clear();
    staticSegmentBoundaries_.clear();
    staticSegmentDirty_.clear();
    staticSegmentOffsets_.clear();
    staticSegmentLastRasterizeMs_.clear();
    staticSpanPlans_.clear();
    staticSegmentsCanvas_ = Vector2i::Zero();
    hasStaticSegmentsSurfaceFromCanvas_ = false;
    staticSegmentsLayerCount_ = 0;
    splitStaticLayersEntity_ = entt::null;
    splitStaticLayersViewport_ = Vector2i::Zero();
    rootDirty_ = false;
  }
  bool anySegmentDirty = false;
  {
    ZoneScopedN("Compositor::resyncSegmentsToLayerSet");
    anySegmentDirty = resyncAndRehydrateSegments(currentCanvasSize, surfaceFromCanvas);
  }
  if (anySegmentDirty) {
    splitStaticLayersEntity_ = entt::null;
    splitStaticLayersViewport_ = Vector2i::Zero();
  }
  {
    ZoneScopedN("Compositor::cascadeTransformDirtyToDescendantSegments");
    cascadeTransformDirtyToDescendantSegments(transformDirtyEntities);
  }
  {
    ZoneScopedN("Compositor::rasterizeDirtyStaticSegments");
    rasterizeDirtyStaticSegments(viewport, surfaceFromCanvas);
  }

  finishFrameAfterStaticSegments(registry, viewport, surfaceFromCanvas, resolveOptions,
                                 currentCanvasSize);
}

namespace {

bool CompatibleIdentitySnapshots(const RendererBitmap& actual, const RendererBitmap& reference) {
  return !actual.empty() && !reference.empty() && actual.dimensions == reference.dimensions &&
         actual.rowBytes == reference.rowBytes && actual.alphaType == reference.alphaType &&
         actual.pixels.size() == reference.pixels.size() &&
         actual.rowBytes >= uint64_t(actual.dimensions.x) * 4u &&
         actual.pixels.size() / actual.rowBytes >= size_t(actual.dimensions.y);
}

}  // namespace

std::unique_ptr<RendererInterface> CompositorController::createPixelIdentityReference() {
  if (isCancelled()) {
    return nullptr;
  }
  auto offscreen = renderer().createOffscreenInstance();
  if (isCancelled()) {
    return nullptr;
  }
  if (!offscreen) {
    lastRenderFrameStats_.pixelIdentityVerification =
        PixelIdentityVerificationStatus::SnapshotUnavailable;
  }
  return offscreen;
}

bool CompositorController::drawPixelIdentityReference(
    RendererInterface& reference, const std::shared_ptr<components::StyleResourceBudget>& work,
    const RenderViewport& viewport, const Transform2d& surfaceFromCanvas) {
  if (isCancelled()) {
    return false;
  }
  // Keep full-document traversal: the separate interruptible range dispatcher does not implement
  // every full-document operation. Poll around this existing bounded operation instead.
  RendererDriver driver(reference, false, nullptr, work);
  driver.draw(document(), viewport, surfaceFromCanvas);
  return !isCancelled();
}

std::optional<RendererBitmap> CompositorController::capturePixelIdentitySnapshot(
    RendererInterface& source) {
  if (isCancelled()) {
    return std::nullopt;
  }
  RendererBitmap snapshot = source.takeSnapshot();
  if (isCancelled()) {
    return std::nullopt;
  }
  if (snapshot.empty()) {
    lastRenderFrameStats_.pixelIdentityVerification =
        PixelIdentityVerificationStatus::SnapshotUnavailable;
    return std::nullopt;
  }
  return snapshot;
}

bool CompositorController::assertPixelIdentityUnlessCancelled(const RendererBitmap& actual,
                                                              const RendererBitmap& reference) {
  if (isCancelled()) {
    return false;
  }
  size_t mismatch = 0;
  for (size_t i = 0; i < actual.pixels.size(); ++i) {
    if (actual.pixels[i] != reference.pixels[i]) {
      ++mismatch;
    }
  }
  if (isCancelled()) {
    return false;
  }
  UTILS_RELEASE_ASSERT_MSG(
      mismatch == 0,
      "Compositor dual-path pixel-identity assertion failed: composited output "
      "differs from full-render reference.");
  return true;
}

void CompositorController::verifyComposedPixelIdentity(const RenderViewport& viewport,
                                                       const Transform2d& surfaceFromCanvas) {
  if (styleWork_->rejected() || composedStyleWorkIncomplete_) {
    lastRenderFrameStats_.pixelIdentityVerification =
        PixelIdentityVerificationStatus::InconclusiveStyleWork;
    return;
  }
  // This diagnostic owns an independent allowance with the same limits. Sharing the depleted
  // frame allowance would change which reference occurrences are admitted. Keep reference pixels
  // offscreen so a refused diagnostic cannot replace the user's presented composition.
  auto offscreen = createPixelIdentityReference();
  if (!offscreen) {
    return;
  }
  const auto actual = capturePixelIdentitySnapshot(renderer());
  if (!actual) {
    return;
  }
  auto referenceWork = std::make_shared<components::StyleResourceBudget>(styleWork_->limits());
  if (!drawPixelIdentityReference(*offscreen, referenceWork, viewport, surfaceFromCanvas)) {
    return;
  }
  if (referenceWork->rejected()) {
    lastRenderFrameStats_.pixelIdentityVerification =
        PixelIdentityVerificationStatus::InconclusiveStyleWork;
    return;
  }
  const auto reference = capturePixelIdentitySnapshot(*offscreen);
  if (!reference) {
    return;
  }
  if (!CompatibleIdentitySnapshots(*actual, *reference)) {
    lastRenderFrameStats_.pixelIdentityVerification =
        PixelIdentityVerificationStatus::SnapshotUnavailable;
    return;
  }
  if (assertPixelIdentityUnlessCancelled(*actual, *reference)) {
    lastRenderFrameStats_.pixelIdentityVerification = PixelIdentityVerificationStatus::Compared;
  }
}

size_t CompositorController::layerCount() const {
  return layers_.size();
}

size_t EffectiveCompositorMemoryBudget() {
#ifdef __EMSCRIPTEN__
  return kBrowserCompositorMemoryBytes;
#else
  return kMaxCompositorMemoryBytes;
#endif
}

size_t EffectiveCompositorHeapBitmapBudget() {
#ifdef __EMSCRIPTEN__
  const size_t heapBytes = emscripten_get_heap_size();
  return std::min(kBrowserCompositorMemoryBytes, heapBytes / 3);
#else
  return kMaxCompositorMemoryBytes;
#endif
}

bool CompositorController::retainedMemoryAtBudget() const {
  const BitmapMemoryBreakdown breakdown = bitmapMemoryBreakdown();
  const size_t heapBitmapBytes = breakdown.segmentBitmapBytes + breakdown.layerBitmapBytes;
  const size_t retainedBytes =
      heapBitmapBytes + breakdown.segmentTextureBytes + breakdown.layerTextureBytes;
  // A frame that rebuilds every tile charges each of them and its frame target, one canvas-sized
  // surface, against the renderer's per-frame surface budget. While a slot is presented directly
  // the editor also holds the composed frame it presents in place of the tiles, a second
  // canvas-sized surface.
  std::uint64_t frameTargetBytes = 0;
  if (hasLastViewport_) {
    const Vector2i canvasSize = BitmapDimensionsForViewport(lastViewport_);
    const std::uint64_t canvasBytes = static_cast<std::uint64_t>(std::max(canvasSize.x, 0)) *
                                      static_cast<std::uint64_t>(std::max(canvasSize.y, 0)) * 4u;
    frameTargetBytes = hasBudgetDirectSlot(canvasSize) ? 2u * canvasBytes : canvasBytes;
  }
  return static_cast<std::uint64_t>(retainedBytes) + frameTargetBytes >=
             static_cast<std::uint64_t>(retainedMemoryBudgetBytes()) ||
         heapBitmapBytes >= heapBitmapBudgetBytes();
}

size_t EffectiveCompositorWorkingSetBudget(bool textureCompositing) {
  (void)textureCompositing;
#ifdef __EMSCRIPTEN__
  return std::min<size_t>(EffectiveCompositorHeapBitmapBudget(), 64ULL * 1024 * 1024);
#else
  return std::min<size_t>(EffectiveCompositorMemoryBudget() / 2u, 128ULL * 1024 * 1024);
#endif
}

bool CompositorController::shouldUseDirectMode(Registry& registry, const RenderViewport& viewport,
                                               const Transform2d& surfaceFromCanvas) const {
  (void)surfaceFromCanvas;
  if (!activeHints_.empty() || owningTilesDragTarget_ != entt::null) {
    return false;
  }
  const Entity rootEntity = document().svgElement().unsafeEntityHandle().entity();
  const Vector2i canvasSize = BitmapDimensionsForViewport(viewport);
  const bool textureCompositing = renderer().supportsTextureSnapshotCompositing();
  const SceneDirectCostEstimate estimate =
      EstimateSceneDirectCost(registry, rootEntity, canvasSize, textureCompositing);
  return ShouldUseDirectFirstMode(estimate, canvasSize, textureCompositing);
}

namespace {

bool RootHasVisibleBackground(const Registry& registry, Entity rootEntity) {
  const auto* style = registry.try_get<components::ComputedStyleComponent>(rootEntity);
  if (style == nullptr || !style->properties()) {
    return false;
  }
  const auto& properties = *style->properties();
  if (!properties.backgroundColor.isSpecified() || properties.display.get() == Display::None) {
    return false;
  }
  const css::RGBA fallback =
      properties.color.isSpecified()
          ? properties.color.get().value().resolve(css::RGBA(0, 0, 0, 255), 1.0f)
          : css::RGBA(0, 0, 0, 255);
  return properties.backgroundColor.get().value().resolve(fallback, 1.0f).a != 0;
}

}  // namespace

bool CompositorController::isDocumentEmptyOrOffCanvas(Registry& registry,
                                                      const RenderViewport& viewport,
                                                      const Transform2d& surfaceFromCanvas) const {
  if (!config_.preserveCompleteTileSet) {
    return false;
  }
  // INVARIANT: Check root background-color before scanning instances and delegate emptiness to
  // computeEntityRangeBounds rather than geometry counts so root backgrounds and bound
  // foreignObject render targets are never discarded as empty.
  const Entity rootEntity = document().svgElement().unsafeEntityHandle().entity();
  if (RootHasVisibleBackground(registry, rootEntity)) {
    return false;
  }
  RenderingInstanceView view(registry);
  if (view.done()) {
    return true;
  }
  const Entity first = view.currentEntity();
  Entity last = first;
  while (!view.done()) {
    last = view.currentEntity();
    view.advance();
  }
  RendererDriver boundsDriver(renderer());
  if (boundsDriver.computeEntityRangeBounds(registry, first, last, viewport, surfaceFromCanvas)
          .has_value()) {
    return false;
  }
  bool unclippedUnknown = false;
  const std::optional<Box2d> unclipped = boundsDriver.computeEntityRangeBounds(
      registry, first, last, viewport, surfaceFromCanvas,
      RendererDriver::EntityRangeBoundsOptions{.clipToCanvas = false,
                                               .outUnknown = &unclippedUnknown});
  if (!unclipped.has_value()) {
    return !unclippedUnknown;
  }
  return PaddedBoundsMissCanvas(*unclipped, /*paddingPx=*/1.0, viewport.size);
}

void CompositorController::releaseRetainedTilesForDirectMode(Registry& registry) {
  mandatoryDetector_.clear();
  complexityBucketer_.clear();
  renderTargetHints_.clear();
  activeHints_.clear();
  pendingDemotions_.clear();
  exclusiveInteractionRoot_ = entt::null;
  selectedBucketDescendant_ = entt::null;
  failedExclusiveInteractionRoot_ = entt::null;
  failedExclusiveCanvasSize_ = Vector2i::Zero();
  owningTilesDragTarget_ = entt::null;
  retryEvictedSpansForInteraction_ = false;
  maskedChildDragRefused_ = entt::null;
  maskedChildDragPieces_.reset();
  resolveLayerAssignments(registry);
  reconcileLayers(registry);
  staticSegments_.clear();
  staticSegmentStyleWorkIncomplete_.clear();
  staticSegmentTextures_.clear();
  staticSegmentBoundaries_.clear();
  staticSegmentDirty_.clear();
  staticSegmentGeneration_.clear();
  staticSegmentLastRasterizeMs_.clear();
  staticSegmentOffsets_.clear();
  staticSpanPlans_.clear();
  staticSegmentsCanvas_ = Vector2i::Zero();
  hasStaticSegmentsSurfaceFromCanvas_ = false;
  staticSegmentsLayerCount_ = 0;
  splitStaticLayersEntity_ = entt::null;
  splitStaticLayersViewport_ = Vector2i::Zero();
  hintsScanned_ = false;
}

void CompositorController::renderDirectModeFrame(const RenderViewport& viewport,
                                                 const Transform2d& surfaceFromCanvas,
                                                 bool markPrepared) {
  const auto drawStart = std::chrono::steady_clock::now();
  RendererDriver driver(renderer(), false, nullptr, styleWork_);
  const bool completed = driver.drawInterruptibly(document(), viewport, surfaceFromCanvas,
                                                  [this]() { return isCancelled(); });
  lastRenderFrameStats_.firstFrameDrawMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStart)
          .count();
  if (!completed) {
    mainRendererHasCachedFrame_ = false;
    directModeActive_ = false;
    directModeEmpty_ = false;
    return;
  }
  directModeActive_ = true;
  directModeEmpty_ = isDocumentEmptyOrOffCanvas(document().registry(), viewport, surfaceFromCanvas);
  mainRendererHasCachedFrame_ = true;
  noteFlatFrameDrawn();
  if (markPrepared) {
    documentPrepared_ = true;
  }
  rootDirty_ = false;
  if (document().registry().ctx().contains<components::RenderTreeState>()) {
    document().registry().ctx().get<components::RenderTreeState>().needsFullRebuild = false;
  }
  lastRenderFrameStats_.directModeFrame = true;
  recordRetainedMemoryHighWater();
}

bool CompositorController::hasAnyRetainedDirectModeState() const {
  return !layers_.empty() || !staticSegments_.empty() || !staticSpanPlans_.empty() ||
         !staticSegmentTextures_.empty() || !activeHints_.empty() || !pendingDemotions_.empty();
}

void CompositorController::prepareDocumentIfNeeded(Registry& registry, bool preparedThisFrame) {
  if (preparedThisFrame) {
    return;
  }
  ParseWarningSink warningSink;
  {
    ZoneScopedN("Compositor::prepareDocumentForRendering");
    RendererUtils::prepareDocumentForRendering(document(), /*verbose=*/false, warningSink,
                                               renderer_.get().preparationScheduler());
  }
  documentPrepared_ = true;
  refreshLayerMetadata();

  // INVARIANT: A rebuild request that stays set would rebuild every later frame.
  if (registry.ctx().contains<components::RenderTreeState>()) {
    registry.ctx().get<components::RenderTreeState>().needsFullRebuild = false;
  }
}

bool CompositorController::tryPrepareDirectFirstFrame(Registry& registry,
                                                      const RenderViewport& viewport,
                                                      const Transform2d& surfaceFromCanvas,
                                                      bool* documentNeedsPrepare,
                                                      bool* preparedThisFrame) {
  if (config_.promotionPolicy != PromotionPolicy::DirectFirst) {
    return false;
  }
  if (documentPrepared_ && *documentNeedsPrepare) {
    ZoneScopedN("Compositor::prepareDocumentForRendering");
    ParseWarningSink warningSink;
    const bool completed = RendererUtils::prepareDocumentForRenderingInterruptibly(
        document(), /*verbose=*/false, warningSink, [this]() { return isCancelled(); },
        renderer_.get().preparationScheduler());
    if (!completed) {
      return true;
    }
    if (registry.ctx().contains<components::RenderTreeState>()) {
      registry.ctx().get<components::RenderTreeState>().needsFullRebuild = false;
    }
    refreshLayerMetadata();
    *preparedThisFrame = true;
  }
  if (!documentPrepared_) {
    return false;
  }
  if (shouldUseDirectMode(registry, viewport, surfaceFromCanvas)) {
    if (hasAnyRetainedDirectModeState()) {
      releaseRetainedTilesForDirectMode(registry);
    }
    renderDirectModeFrame(viewport, surfaceFromCanvas, /*markPrepared=*/true);
    return true;
  }
  if (directModeActive_) {
    directModeActive_ = false;
    directModeEmpty_ = false;
    hintsScanned_ = false;
    rootDirty_ = true;
    // INVARIANT: Re-enter the prepare/detector block below so hintsScanned_ flips true on the
    // transition frame instead of forcing the next drag-release frame off the fast path.
    *documentNeedsPrepare = true;
  }
  return false;
}

bool CompositorController::shouldEnterDirectModeAfterFirstFrame(
    Registry& registry, const RenderViewport& viewport, const Transform2d& surfaceFromCanvas) {
  if (config_.promotionPolicy == PromotionPolicy::DirectFirst &&
      shouldUseDirectMode(registry, viewport, surfaceFromCanvas)) {
    directModeActive_ = true;
    directModeEmpty_ = isDocumentEmptyOrOffCanvas(registry, viewport, surfaceFromCanvas);
    lastRenderFrameStats_.directModeFrame = true;
    recordRetainedMemoryHighWater();
    return true;
  }
  directModeActive_ = false;
  directModeEmpty_ = false;
  return false;
}

void CompositorController::finishDirectFirstWarmup() {
  if (config_.promotionPolicy != PromotionPolicy::DirectFirst) {
    return;
  }
  evictForWorkingSetBudget(document().registry());
  recordRetainedMemoryHighWater();
}

void CompositorController::recordRetainedMemoryHighWater() {
  const size_t currentBytes = totalBitmapMemory();
  if (currentBytes > peakRetainedBytes_) {
    peakRetainedBytes_ = currentBytes;
  }
  lastRenderFrameStats_.peakRetainedBytes = peakRetainedBytes_;
}

bool CompositorController::evictLayerToDirect(CompositorLayer& layer) {
  if (!layer.hasRenderablePayload()) {
    return false;
  }
  layer.releasePayload();
  ImmediateLayerPlan plan = layer.immediatePlan();
  plan.immediate = true;
  plan.budgetImmediate = true;
  plan.budgetCanvasSize =
      hasLastViewport_ ? BitmapDimensionsForViewport(lastViewport_) : Vector2i::Zero();
  layer.setImmediatePlan(plan);
  layer.clearDirty();
  ++lastRenderFrameStats_.evictionCount;
  ++evictionTotal_;
  return true;
}

void CompositorController::evictBucketOnlyLayers(Registry& registry, size_t budget) {
  for (CompositorLayer& layer : layers_) {
    if (totalBitmapMemory() <= budget) {
      return;
    }
    if (activeHints_.contains(layer.entity())) {
      continue;
    }
    const auto* hints = registry.try_get<CompositorHintComponent>(layer.entity());
    const bool bucketOnly =
        hints != nullptr && !hints->entries.empty() &&
        std::all_of(hints->entries.begin(), hints->entries.end(), [](const HintEntry& entry) {
          return entry.source == HintSource::ComplexityBucket;
        });
    if (bucketOnly && evictLayerToDirect(layer)) {
      complexityBucketer_.dropHint(layer.entity());
    }
  }
}

void CompositorController::evictFilterFreeLayers(Registry& registry, size_t budget) {
  for (CompositorLayer& layer : layers_) {
    if (totalBitmapMemory() <= budget) {
      return;
    }
    if (activeHints_.contains(layer.entity())) {
      continue;
    }
    const auto* instance = registry.try_get<components::RenderingInstanceComponent>(layer.entity());
    if (instance == nullptr || !instance->resolvedFilter.has_value()) {
      static_cast<void>(evictLayerToDirect(layer));
    }
  }
}

size_t CompositorController::findLargestEvictableStaticSegment() const {
  size_t bestIdx = staticSegments_.size();
  size_t bestBytes = 0;
  for (size_t i = 0; i < staticSegments_.size() && i < staticSpanPlans_.size(); ++i) {
    if (!IsStaticSpanImmediateSafe(staticSpanPlans_[i])) {
      continue;
    }
    size_t slotBytes = staticSegments_[i].pixels.size();
    if (i < staticSegmentTextures_.size() && staticSegmentTextures_[i] != nullptr) {
      const Vector2i dims = staticSegmentTextures_[i]->dimensions();
      if (dims.x > 0 && dims.y > 0) {
        slotBytes += static_cast<size_t>(dims.x) * static_cast<size_t>(dims.y) * 4u;
      }
    }
    if (slotBytes > bestBytes) {
      bestBytes = slotBytes;
      bestIdx = i;
    }
  }
  return bestIdx;
}

void CompositorController::evictStaticSegment(size_t index) {
  staticSegments_[index] = RendererBitmap{};
  if (index < staticSegmentTextures_.size()) {
    staticSegmentTextures_[index].reset();
  }
  if (index < staticSegmentStyleWorkIncomplete_.size()) {
    staticSegmentStyleWorkIncomplete_[index] = false;
  }
  if (index < staticSegmentDirty_.size()) {
    staticSegmentDirty_[index] = false;
  }
  staticSpanPlans_[index].mode = StaticSpanMode::Immediate;
  staticSpanPlans_[index].budgetImmediate = true;
  staticSpanPlans_[index].budgetCanvasSize =
      hasLastViewport_ ? BitmapDimensionsForViewport(lastViewport_) : Vector2i::Zero();
  ++lastRenderFrameStats_.evictionCount;
  ++evictionTotal_;
}

bool CompositorController::hasLiveInteraction() const {
  return std::ranges::any_of(
      activeHints_, [this](const auto& entry) { return !pendingDemotions_.contains(entry.first); });
}

void CompositorController::evictForWorkingSetBudget(Registry& registry) {
  const size_t budget = workingSetMemoryBudgetBytes();
  if (totalBitmapMemory() <= budget) {
    return;
  }
  // INVARIANT: Keep every tile during an interaction. A slot without a tile makes each pointer move
  // compose the document. Only the hard limits on retained pixels still evict.
  if (hasLiveInteraction() && !retainedMemoryAtBudget()) {
    return;
  }
  evictBucketOnlyLayers(registry, budget);
  evictFilterFreeLayers(registry, budget);
  while (totalBitmapMemory() > budget) {
    const size_t bestIdx = findLargestEvictableStaticSegment();
    if (bestIdx >= staticSegments_.size()) {
      break;
    }
    evictStaticSegment(bestIdx);
  }
  lastRenderFrameStats_.evictionTotal = evictionTotal_;
}

bool CompositorController::resyncAndRehydrateSegments(const Vector2i& currentCanvasSize,
                                                      const Transform2d& surfaceFromCanvas) {
  const bool resynced = resyncSegmentsToLayerSet(currentCanvasSize, surfaceFromCanvas);
  return rehydratePayloadlessSpansForInteraction() || resynced;
}

namespace {

bool ShouldRehydratePayloadlessSpan(CompositorController::StaticSpanPlan& plan, bool hasPayload,
                                    bool retryEvicted) {
  if (plan.mode != StaticSpanMode::Immediate || hasPayload) {
    return false;
  }
  if (!plan.budgetImmediate) {
    return true;
  }
  if (!retryEvicted) {
    return false;
  }
  ClearSpanWorkingSetEvictionLatch(plan);
  return true;
}

}  // namespace

bool CompositorController::rehydratePayloadlessSpansForInteraction() {
  if (config_.promotionPolicy != PromotionPolicy::DirectFirst || activeHints_.empty()) {
    retryEvictedSpansForInteraction_ = false;
    return false;
  }
  const bool retryEvicted = std::exchange(retryEvictedSpansForInteraction_, false);
  bool dirtiedAny = false;
  for (size_t i = 0; i < staticSpanPlans_.size() && i < staticSegmentDirty_.size(); ++i) {
    const bool hasPayload =
        (i < staticSegments_.size() && !staticSegments_[i].empty()) ||
        (i < staticSegmentTextures_.size() && staticSegmentTextures_[i] != nullptr);
    if (ShouldRehydratePayloadlessSpan(staticSpanPlans_[i], hasPayload, retryEvicted)) {
      staticSegmentDirty_[i] = true;
      dirtiedAny = true;
    }
  }
  return dirtiedAny;
}

bool CompositorController::hasPayloadlessImmediateSlot() const {
  for (const CompositorLayer& layer : layers_) {
    if (layer.isImmediate() && !layer.hasRenderablePayload()) {
      return true;
    }
  }
  for (size_t i = 0; i < staticSpanPlans_.size(); ++i) {
    if (staticSpanPlans_[i].mode != StaticSpanMode::Immediate) {
      continue;
    }
    const bool hasBitmap = i < staticSegments_.size() && !staticSegments_[i].empty();
    const bool hasTexture =
        i < staticSegmentTextures_.size() && staticSegmentTextures_[i] != nullptr;
    if (!hasBitmap && !hasTexture) {
      return true;
    }
  }
  return false;
}

size_t CompositorController::workingSetMemoryBudgetBytes() const {
  return config_.workingSetMemoryBudgetBytes.value_or(
      EffectiveCompositorWorkingSetBudget(renderer().supportsTextureSnapshotCompositing()));
}

size_t CompositorController::retainedMemoryBudgetBytes() const {
  return config_.retainedMemoryBudgetBytes.value_or(EffectiveCompositorMemoryBudget());
}

size_t CompositorController::heapBitmapBudgetBytes() const {
  return config_.heapBitmapBudgetBytes.value_or(EffectiveCompositorHeapBitmapBudget());
}

size_t CompositorController::totalBitmapMemory() const {
  const BitmapMemoryBreakdown breakdown = bitmapMemoryBreakdown();
  return breakdown.segmentBitmapBytes + breakdown.segmentTextureBytes + breakdown.layerBitmapBytes +
         breakdown.layerTextureBytes;
}

CompositorController::BitmapMemoryBreakdown CompositorController::bitmapMemoryBreakdown() const {
  BitmapMemoryBreakdown breakdown;
  for (const auto& segment : staticSegments_) {
    breakdown.segmentBitmapBytes += segment.pixels.size();
    if (!segment.pixels.empty()) {
      ++breakdown.segmentCount;
    }
  }
  for (const auto& texture : staticSegmentTextures_) {
    if (texture == nullptr) {
      continue;
    }
    const Vector2i dims = texture->dimensions();
    breakdown.segmentTextureBytes += static_cast<size_t>(dims.x) * static_cast<size_t>(dims.y) * 4u;
  }
  for (const auto& layer : layers_) {
    bool holdsPixels = false;
    // `bitmap()` may explicitly read a texture snapshot back to the CPU for diagnostics. Memory
    // accounting must remain observational and must not create a second copy of every GPU layer.
    if (layer.hasValidBitmap()) {
      breakdown.layerBitmapBytes += layer.bitmap().pixels.size();
      holdsPixels = holdsPixels || !layer.bitmap().pixels.empty();
    }
    if (layer.textureSnapshot() != nullptr) {
      const Vector2i dims = layer.textureSnapshot()->dimensions();
      breakdown.layerTextureBytes += static_cast<size_t>(dims.x) * static_cast<size_t>(dims.y) * 4u;
      holdsPixels = true;
    }
    if (holdsPixels) {
      ++breakdown.layerCount;
    }
  }
  // Pieces held for a masked-child drag are layer textures for the length of the drag.
  breakdown.layerTextureBytes += maskedChildDragPieceBytes();
  return breakdown;
}

CompositorLayer* CompositorController::findLayer(Entity entity) {
  auto it = std::find_if(layers_.begin(), layers_.end(), [entity](const CompositorLayer& layer) {
    return layer.entity() == entity;
  });
  return it != layers_.end() ? &(*it) : nullptr;
}

const CompositorLayer* CompositorController::findLayer(Entity entity) const {
  auto it = std::find_if(layers_.begin(), layers_.end(), [entity](const CompositorLayer& layer) {
    return layer.entity() == entity;
  });
  return it != layers_.end() ? &(*it) : nullptr;
}

}  // namespace donner::svg::compositor
