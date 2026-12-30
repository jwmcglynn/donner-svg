/// @file
/// CompositorController snapshot queries, thumbnail generation, and layer reset/policy controls.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/compositor/CompositorControllerInternal.h"
#include "donner/svg/renderer/PixelFormatUtils.h"

namespace donner::svg::compositor {

namespace {

void ScaleStraightAlphaOpacityInPlace(std::vector<uint8_t>& rgba, double opacity) {
  if (opacity >= 1.0) {
    return;
  }
  const double clampedOpacity = std::clamp(opacity, 0.0, 1.0);
  for (size_t i = 0; i + 3u < rgba.size(); i += 4u) {
    const uint8_t scaledAlpha =
        static_cast<uint8_t>(std::lround(static_cast<double>(rgba[i + 3u]) * clampedOpacity));
    rgba[i + 3u] = scaledAlpha;
    if (scaledAlpha == 0u) {
      rgba[i + 0u] = 0u;
      rgba[i + 1u] = 0u;
      rgba[i + 2u] = 0u;
    }
  }
}

/// Nearest-neighbor downsample of an RGBA8 bitmap into a straight-alpha thumbnail of at
/// most `kLayerThumbnailMaxSide` on the longer side, preserving aspect.
/// Output is tightly packed straight-alpha (`AlphaType::Unpremultiplied`, no row padding)
/// so the editor can hand it directly to `glTexImage2D` or ImGui texture uploaders.
void BuildThumbnail(const RendererBitmap& bitmap, Vector2i* outDims,
                    std::vector<uint8_t>* outPixels, double opacity = 1.0) {
  *outDims = Vector2i::Zero();
  outPixels->clear();

  if (bitmap.empty()) {
    return;
  }

  const int srcW = bitmap.dimensions.x;
  const int srcH = bitmap.dimensions.y;
  const int longSide = std::max(srcW, srcH);
  const int maxSide = CompositorController::kLayerThumbnailMaxSide;

  int thumbW;
  int thumbH;
  if (longSide <= maxSide) {
    thumbW = srcW;
    thumbH = srcH;
  } else {
    const double scale = static_cast<double>(maxSide) / static_cast<double>(longSide);
    thumbW = std::max(1, static_cast<int>(std::lround(srcW * scale)));
    thumbH = std::max(1, static_cast<int>(std::lround(srcH * scale)));
  }

  outDims->x = thumbW;
  outDims->y = thumbH;
  outPixels->resize(static_cast<size_t>(thumbW) * static_cast<size_t>(thumbH) * 4u);

  const size_t srcRowBytes =
      bitmap.rowBytes != 0u ? bitmap.rowBytes : static_cast<size_t>(srcW) * 4u;

  for (int y = 0; y < thumbH; ++y) {
    const int srcY = std::min(srcH - 1, (y * srcH) / thumbH);
    const uint8_t* srcRow = bitmap.pixels.data() + static_cast<size_t>(srcY) * srcRowBytes;
    uint8_t* dstRow = outPixels->data() + static_cast<size_t>(y) * static_cast<size_t>(thumbW) * 4u;
    for (int x = 0; x < thumbW; ++x) {
      const int srcX = std::min(srcW - 1, (x * srcW) / thumbW);
      const uint8_t* srcPx = srcRow + static_cast<size_t>(srcX) * 4u;
      uint8_t* dstPx = dstRow + static_cast<size_t>(x) * 4u;
      dstPx[0] = srcPx[0];
      dstPx[1] = srcPx[1];
      dstPx[2] = srcPx[2];
      dstPx[3] = srcPx[3];
    }
  }
  if (bitmap.alphaType == AlphaType::Premultiplied) {
    UnpremultiplyRgbaInPlace(*outPixels);
  }
  ScaleStraightAlphaOpacityInPlace(*outPixels, opacity);
}

void ApplySpanPlanToTile(const CompositorController::StaticSpanPlan& spanPlan,
                         CompositorController::CompositeTileSnapshot& tile) {
  tile.immediate = spanPlan.mode == StaticSpanMode::Immediate;
  tile.staticHeuristicImmediate = spanPlan.staticHeuristicImmediate;
  tile.dynamicHeuristicImmediate = spanPlan.dynamicHeuristicImmediate;
  tile.demotedDynamicImmediate = spanPlan.demotedDynamicImmediate;
  tile.immediateBudgetChargeMs = spanPlan.immediateBudgetChargeMs;
  tile.immediateBudgetMs = spanPlan.immediateBudgetMs;
  tile.estimatedDrawOps = spanPlan.estimatedDrawOps;
  tile.estimatedPathVerbs = spanPlan.estimatedPathVerbs;
  tile.hasExpensiveEffect = spanPlan.hasExpensiveEffect;
  tile.visible = spanPlan.visible;
  tile.boundsCanvas = spanPlan.boundsCanvas;
  tile.estimatedRetainedBytes = spanPlan.estimatedRetainedBytes;
  tile.estimatedRedrawCost = spanPlan.estimatedRedrawCost;
  tile.estimatedCacheOverheadCost = spanPlan.estimatedCacheOverheadCost;
  tile.spanRangeLabel = spanPlan.spanRangeLabel;
}

void ApplyLayerPlanToTile(const ImmediateLayerPlan& layerPlan,
                          CompositorController::CompositeTileSnapshot& tile) {
  tile.immediate = layerPlan.immediate;
  tile.staticHeuristicImmediate = layerPlan.staticHeuristicImmediate;
  tile.dynamicHeuristicImmediate = layerPlan.dynamicHeuristicImmediate;
  tile.demotedDynamicImmediate = layerPlan.demotedDynamicImmediate;
  tile.immediateBudgetChargeMs = layerPlan.immediateBudgetChargeMs;
  tile.immediateBudgetMs = layerPlan.immediateBudgetMs;
  tile.estimatedDrawOps = layerPlan.estimatedDrawOps;
  tile.estimatedPathVerbs = layerPlan.estimatedPathVerbs;
  tile.hasExpensiveEffect = layerPlan.hasExpensiveEffect;
  tile.visible = layerPlan.visible;
  tile.boundsCanvas = layerPlan.boundsCanvas;
  tile.estimatedRetainedBytes = layerPlan.estimatedRetainedBytes;
  tile.estimatedRedrawCost = layerPlan.estimatedRedrawCost;
  tile.estimatedCacheOverheadCost = layerPlan.estimatedCacheOverheadCost;
}

CompositorController::CompositeTileSnapshot BuildCompositeTileSnapshot(
    CompositorController::CompositeTileSnapshot::Kind kind, std::string id, std::string label,
    const RendererBitmap* bitmap, const std::shared_ptr<const RendererTextureSnapshot>& texture,
    uint64_t generation, double lastRasterizeMs, bool isDragTarget,
    const CompositorController::StaticSpanPlan* spanPlan, const ImmediateLayerPlan* layerPlan,
    double opacity, bool includeThumbnails) {
  CompositorController::CompositeTileSnapshot tile;
  tile.kind = kind;
  tile.id = std::move(id);
  tile.label = std::move(label);
  tile.generation = generation;
  tile.lastRasterizeMs = lastRasterizeMs;
  tile.isDragTarget = isDragTarget;
  tile.opacity = std::clamp(opacity, 0.0, 1.0);
  if (spanPlan != nullptr) {
    ApplySpanPlanToTile(*spanPlan, tile);
  } else if (layerPlan != nullptr) {
    ApplyLayerPlanToTile(*layerPlan, tile);
  }
  tile.hasValidBitmap = (bitmap != nullptr && !bitmap->empty()) || texture != nullptr;
  if (tile.hasValidBitmap) {
    tile.bitmapDims = bitmap != nullptr ? bitmap->dimensions : texture->dimensions();
    if (includeThumbnails && bitmap != nullptr) {
      BuildThumbnail(*bitmap, &tile.thumbnailDims, &tile.thumbnailPixels, opacity);
    }
    tile.textureSnapshot = texture;
  }
  return tile;
}

std::optional<CompositorController::CompositeTileSnapshot> BuildSegmentTileSnapshot(
    size_t index, const std::vector<RendererBitmap>& staticSegments,
    const std::vector<std::shared_ptr<const RendererTextureSnapshot>>& staticSegmentTextures,
    const std::vector<uint64_t>& staticSegmentGeneration,
    const std::vector<double>& staticSegmentLastRasterizeMs,
    const std::vector<CompositorController::StaticSpanPlan>& staticSpanPlans,
    bool includeThumbnails) {
  const RendererBitmap* segmentBitmap =
      (index < staticSegments.size() && HasPublicTileBitmap(staticSegments[index]))
          ? &staticSegments[index]
          : nullptr;
  const std::shared_ptr<const RendererTextureSnapshot> segmentTexture =
      index < staticSegmentTextures.size() ? staticSegmentTextures[index] : nullptr;
  if (segmentBitmap == nullptr && segmentTexture == nullptr) {
    return std::nullopt;
  }
  char label[32];
  std::snprintf(label, sizeof(label), "segment %zu", index);
  char id[32];
  std::snprintf(id, sizeof(id), "seg:%zu", index);
  const uint64_t segGen =
      index < staticSegmentGeneration.size() ? staticSegmentGeneration[index] : 0u;
  const double segMs =
      index < staticSegmentLastRasterizeMs.size() ? staticSegmentLastRasterizeMs[index] : 0.0;
  const CompositorController::StaticSpanPlan* spanPlan =
      index < staticSpanPlans.size() ? &staticSpanPlans[index] : nullptr;
  return BuildCompositeTileSnapshot(CompositorController::CompositeTileSnapshot::Kind::Segment, id,
                                    label, segmentBitmap, segmentTexture, segGen, segMs,
                                    /*isDragTarget=*/false, spanPlan, /*layerPlan=*/nullptr, 1.0,
                                    includeThumbnails);
}

CompositorController::CompositeTileSnapshot BuildLayerTileSnapshot(const CompositorLayer& layer,
                                                                   bool isDragTarget,
                                                                   bool includeThumbnails) {
  char label[64];
  std::snprintf(label, sizeof(label), isDragTarget ? "layer #%u (drag)" : "layer #%u",
                static_cast<unsigned>(layer.entity()));
  char id[48];
  std::snprintf(id, sizeof(id), "layer:%u", static_cast<unsigned>(layer.entity()));
  return BuildCompositeTileSnapshot(
      CompositorController::CompositeTileSnapshot::Kind::Layer, id, label, PublicLayerBitmap(layer),
      layer.textureSnapshot(), layer.generation(), layer.lastRasterizeMs(), isDragTarget,
      /*spanPlan=*/nullptr, &layer.immediatePlan(), layer.opacity(), includeThumbnails);
}

}  // namespace

std::vector<CompositorController::CompositeTileSnapshot>
CompositorController::snapshotCompositeTiles(SnapshotThumbnails thumbnails) const {
  std::vector<CompositeTileSnapshot> tiles;
  const bool includeThumbnails = thumbnails == SnapshotThumbnails::Include;

  // Always emit the full segments+layers paint-order breakdown - even
  // when the editor's split-bitmap optimization is active. User
  // feedback on commit `74083723`: "we just split the current segment
  // into three layers and keep the other tiles surrounding it
  // unmodified" - showing only `bg/drag/fg` collapses the source-of-
  // truth structure and hides which sibling layers the drag target
  // sits among. Highlight the drag target inline; append the composed
  // bg/fg below as auxiliary views.
  const size_t layerCount = layers_.size();
  for (size_t i = 0; i <= layerCount; ++i) {
    if (std::optional<CompositeTileSnapshot> segmentTile = BuildSegmentTileSnapshot(
            i, staticSegments_, staticSegmentTextures_, staticSegmentGeneration_,
            staticSegmentLastRasterizeMs_, staticSpanPlans_, includeThumbnails);
        segmentTile.has_value()) {
      tiles.push_back(std::move(*segmentTile));
    }
    if (i < layerCount) {
      const CompositorLayer& layer = layers_[i];
      const bool isDragTarget =
          layer.entity() == splitStaticLayersEntity_ || isActiveDragTarget(layer.entity());
      tiles.push_back(BuildLayerTileSnapshot(layer, isDragTarget, includeThumbnails));
    }
  }

  // Bg/fg tiles no longer exist (the compositor doesn't
  // pre-flatten - the editor blits segments and layers directly).
  // The Kind::Background / Kind::Foreground enum values are retained
  // for source compatibility but `snapshotCompositeTiles` no longer
  // emits them.
  return tiles;
}

CompositorController::StateSnapshot CompositorController::snapshotState() const {
  StateSnapshot out;
  out.activeHintsCount = static_cast<uint32_t>(activeHints_.size());
  out.layerCount = static_cast<uint32_t>(layers_.size());
  out.splitPathActive = hasSplitStaticLayers();
  out.firstFrameWarmupPending = firstFrameWarmupPending_;
  out.splitStaticLayersEntity = splitStaticLayersEntity_;
  out.canvasSize = staticSegmentsCanvas_;
  out.lastPromoteRefusalReason = lastPromoteRefusalReason_;
  out.lastPromoteRefusalEntity = lastPromoteRefusalEntity_;
  return out;
}

std::vector<CompositorController::SegmentInspectorRow>
CompositorController::snapshotSegmentInspectorRows() const {
  const size_t count = staticSegments_.size();
  std::vector<SegmentInspectorRow> rows;
  rows.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    SegmentInspectorRow row;
    row.slotIndex = i;
    const RendererBitmap& bitmap = staticSegments_[i];
    const std::shared_ptr<const RendererTextureSnapshot> texture =
        i < staticSegmentTextures_.size() ? staticSegmentTextures_[i] : nullptr;
    row.hasValidBitmap = !bitmap.empty() || texture != nullptr;
    if (!bitmap.empty()) {
      row.bitmapSize = bitmap.dimensions;
    } else if (texture != nullptr) {
      row.bitmapSize = texture->dimensions();
    }
    if (i < staticSegmentOffsets_.size()) {
      row.canvasOffset = staticSegmentOffsets_[i];
    }
    if (i < staticSegmentGeneration_.size()) {
      row.generation = staticSegmentGeneration_[i];
    }
    if (i < staticSegmentLastRasterizeMs_.size()) {
      row.lastRasterizeMs = staticSegmentLastRasterizeMs_[i];
    }
    if (i < staticSegmentDirty_.size()) {
      row.dirty = staticSegmentDirty_[i];
    }
    rows.push_back(std::move(row));
  }
  return rows;
}

std::vector<CompositorController::LayerInspectorRow>
CompositorController::snapshotLayerInspectorRows(SnapshotThumbnails thumbnails) const {
  std::vector<LayerInspectorRow> rows;
  rows.reserve(layers_.size());
  const bool includeThumbnails = thumbnails == SnapshotThumbnails::Include;
  for (const CompositorLayer& layer : layers_) {
    LayerInspectorRow row;
    row.layerId = layer.id();
    row.entity = layer.entity();
    if (layer.hasValidBitmap()) {
      row.bitmapSize = layer.bitmap().dimensions;
      if (includeThumbnails) {
        BuildThumbnail(layer.bitmap(), &row.thumbnailDims, &row.thumbnailPixels, layer.opacity());
      }
    } else if (layer.textureSnapshot() != nullptr) {
      row.bitmapSize = layer.textureSnapshot()->dimensions();
    }
    row.generation = layer.generation();
    row.rasterizeCount = layer.rasterizeCount();
    row.lastRasterizeMs = layer.lastRasterizeMs();
    row.dirty = layer.isDirty();
    row.hasValidBitmap = layer.hasRenderablePayload();
    row.fallbackReasons = layer.fallbackReasons();
    row.fallbackReasonsText = FallbackReasonToString(layer.fallbackReasons());
    row.canvasOffset = layer.canvasOffset();
    rows.push_back(std::move(row));
  }
  return rows;
}

bool CompositorController::hasSplitStaticLayers() const {
  // The editor blits segments + layers
  // directly, no bg/fg flatten step exists anymore. "Split static
  // layers active" now means "there is at least one editor-promoted
  // drag target with a rasterized layer the editor can upload". Bucket
  // layers stay static during a drag and don't invalidate the split, so
  // we check `activeHints_` (explicit promotions) rather than
  // `layers_.size()`.
  //
  // Hysteresis wrinkle: pending-demote entries linger in `activeHints_` for
  // the hysteresis window. Counting them would mean a selection-
  // change drag (demote old → promote new) can otherwise disable the
  // `skipMainCompose` optimization for ~30 renderFrames and force
  // `composeLayers` to do 2N+1 bitmap blits every fast-path drag frame
  // at canvas scale - visible to the operator as "fast path counter
  // bumps but framerate stays low, worse at higher zoom". Count only
  // entries NOT pending demotion.
  // Split-static presentation is a SINGLE-drag-target optimization: the editor
  // blits exactly one promoted layer over the static remainder. It applies
  // only when there is exactly one live (non-pending-demote) promoted hint.
  // Count all live hints first - do NOT early-return on the first ActiveDrag
  // hint, or two simultaneously-promoted layers would both look like a split
  // when only a single drag target is allowed. Pinned by
  // `MultiplePromotedLayersDoNotBuildSplitStaticLayers` (>=2 promoted => false)
  // and `M9PendingDemoteKeepsHasSplitStaticLayersTrue` (sibling pending-demote
  // is skipped, leaving one live hint => true).
  uint32_t liveHints = 0;
  Entity liveCandidate = entt::null;
  for (const auto& [hintEntity, hint] : activeHints_) {
    if (pendingDemotions_.contains(hintEntity)) {
      continue;
    }
    ++liveHints;
    liveCandidate = hintEntity;
  }
  if (liveHints != 1) {
    return false;
  }
  const CompositorLayer* layer = findLayer(liveCandidate);
  return layer != nullptr && layer->hasRenderablePayload();
}

const RendererBitmap& CompositorController::layerBitmapOf(Entity entity) const {
  static const RendererBitmap kEmptyBitmap;
  const CompositorLayer* layer = findLayer(entity);
  return layer ? layer->bitmap() : kEmptyBitmap;
}

Vector2d CompositorController::layerCanvasOffsetOf(Entity entity) const {
  const CompositorLayer* layer = findLayer(entity);
  return layer ? layer->canvasOffset() : Vector2d::Zero();
}

void CompositorController::resetAllLayers(bool documentReplaced) {
  Registry& registry = document().registry();
  if (documentReplaced) {
    // Old Registry was destroyed-and-reconstructed in place; the hints'
    // cached `Registry*` points at a live object that knows nothing about
    // the old entity IDs. Defuse every hint before clearing so the dtors
    // don't dereference into entt sparse-set pages that don't exist in the
    // new registry. The old `CompositorHintComponent`s went down with the
    // old entity space, so there's nothing to clean up.
    for (auto& [entity, hint] : activeHints_) {
      hint.release();
    }
    for (auto& [entity, hint] : renderTargetHints_) {
      hint.release();
    }
    mandatoryDetector_.releaseAllHintsNoClean();
    complexityBucketer_.releaseAllHintsNoClean();
  } else {
    // Registry is still live - run the normal RAII cleanup so the resolver
    // can see the hints disappear and strip orphan `ComputedLayerAssignment
    // Component`s.
    mandatoryDetector_.clear();
    complexityBucketer_.clear();
  }
  renderTargetHints_.clear();
  activeHints_.clear();
  exclusiveInteractionRoot_ = entt::null;
  selectedBucketDescendant_ = entt::null;
  failedExclusiveInteractionRoot_ = entt::null;
  failedExclusiveCanvasSize_ = Vector2i::Zero();
  owningTilesDragTarget_ = entt::null;
  maskedChildDragRefused_ = entt::null;
  maskedChildDragPieces_.reset();
  // The hysteresis queue is tied to the old entity space; both
  // document-replaced and live-registry resets must drop it.
  pendingDemotions_.clear();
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
  rootDirty_ = true;
  documentPrepared_ = false;
  hintsScanned_ = false;
  firstFrameWarmupPending_ = false;
  directModeActive_ = false;
  if (documentReplaced) {
    peakRetainedBytes_ = 0;
    evictionTotal_ = 0;
  }
  // Main renderer's cached frame is for the old document - invalidate
  // so the next `composeLayers` does a full first-frame compose.
  mainRendererHasCachedFrame_ = false;
  hasLastSurfaceFromCanvas_ = false;
}

void CompositorController::setTightBoundedSegmentsEnabled(bool enabled) {
  if (config_.tightBoundedSegments == enabled) {
    return;
  }
  config_.tightBoundedSegments = enabled;
  // Existing cached segments were rasterized under the previous policy
  // - a segment rasterized tight has a non-zero offset that the
  // full-canvas path would mis-apply on compose, and vice versa. Mark
  // every slot dirty so the next frame rebuilds under the new policy.
  markAllSegmentsDirty();
}

}  // namespace donner::svg::compositor
