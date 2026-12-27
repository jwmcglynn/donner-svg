/// @file
/// EditorControlSession render tools and diagnostics: driving the async
/// renderer for captured frames, the headless texture cache that mirrors the
/// editor's presented-frame composition, and compositor/session state JSON.

#include <pixelmatch/pixelmatch.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/editor/AttributeWriteback.h"
#include "donner/editor/PresentationRenderScheduler.h"
#include "donner/editor/PresentedFrameComposer.h"
#include "donner/editor/TransformSyntaxPreserving.h"
#include "donner/editor/ViewportState.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/compositor/ScopedCompositorHint.h"
#include "donner/svg/internal/RenderingDiagnostics.h"
#include "donner/svg/renderer/RendererImageIO.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/resources/RasterImageDecoder.h"
#include "nlohmann/json.hpp"
#include "tools/mcp-servers/editor-control/EditorControlReferenceRegion.h"
#include "tools/mcp-servers/editor-control/EditorControlSessionInternal.h"

namespace donner::editor::mcp {

namespace {

using nlohmann::json;

std::optional<SelectTool::ActiveDragPreview> DragPreviewFromRenderRequest(
    const std::optional<RenderRequest::DragPreview>& preview) {
  if (!preview.has_value() || preview->entity == entt::null) {
    return std::nullopt;
  }

  return SelectTool::ActiveDragPreview{
      .entity = preview->entity,
      .extraEntities = preview->extraEntities,
      .translation = preview->translation,
      .documentFromCachedDocument = preview->documentFromCachedDocument,
      .dragGeneration = preview->dragGeneration,
  };
}

std::string CompositeTileKindName(
    svg::compositor::CompositorController::CompositeTileSnapshot::Kind kind) {
  using Kind = svg::compositor::CompositorController::CompositeTileSnapshot::Kind;
  switch (kind) {
    case Kind::Background: return "background";
    case Kind::Foreground: return "foreground";
    case Kind::Segment: return "segment";
    case Kind::Layer: return "layer";
  }
  return "unknown";
}

std::string PromoteRefusalReasonName(
    svg::compositor::CompositorController::PromoteRefusalReason reason) {
  using Reason = svg::compositor::CompositorController::PromoteRefusalReason;
  switch (reason) {
    case Reason::None: return "none";
    case Reason::InvalidEntity: return "invalid_entity";
    case Reason::LayerLimit: return "layer_limit";
    case Reason::MemoryLimit: return "memory_limit";
    case Reason::DescendantPromoted: return "descendant_promoted";
  }
  return "unknown";
}

json CompositeTileSnapshotJson(
    const svg::compositor::CompositorController::CompositeTileSnapshot& tile, int index) {
  return json{
      {"index", index},
      {"kind", CompositeTileKindName(tile.kind)},
      {"id", tile.id},
      {"label", tile.label},
      {"bitmap_dims", VectorToJson(tile.bitmapDims)},
      {"generation", tile.generation},
      {"last_rasterize_ms", tile.lastRasterizeMs},
      {"has_valid_bitmap", tile.hasValidBitmap},
      {"is_drag_target", tile.isDragTarget},
      {"span_range_label", tile.spanRangeLabel},
      {"immediate", tile.immediate},
      {"visible", tile.visible},
      {"thumbnail_dims", VectorToJson(tile.thumbnailDims)},
      {"thumbnail_bytes", tile.thumbnailPixels.size()},
  };
}

}  // namespace

void EditorControlSession::HeadlessTextureCache::reset() {
  tileTextures_.clear();
  tiles_.clear();
}

void EditorControlSession::HeadlessTextureCache::uploadComposited(
    const RenderResult::CompositedPreview& preview) {
  std::unordered_set<std::string> liveIds;
  liveIds.reserve(preview.tiles.size());

  tiles_.clear();
  tiles_.reserve(preview.tiles.size());

  for (const RenderResult::CompositedTile& tile : preview.tiles) {
    svg::RendererBitmap textureReadback;
    const svg::RendererBitmap* payload = &tile.bitmap;
    if (payload->empty() && tile.textureSnapshot != nullptr) {
      textureReadback = tile.textureSnapshot->takeSnapshot();
      payload = &textureReadback;
    }

    const bool reusingExistingTexture = payload->empty();
    if (reusingExistingTexture) {
      const auto cachedIt = tileTextures_.find(tile.id);
      if (cachedIt == tileTextures_.end()) {
        continue;
      }

      liveIds.insert(tile.id);
      DisplayTileView view;
      view.kind = cachedIt->second.kind;
      view.layerEntity = tile.layerEntity;
      view.id = tile.id;
      view.generation = cachedIt->second.generation;
      view.bitmapDimsPx = cachedIt->second.bitmapDimsPx;
      view.canvasOffsetDoc = tile.canvasOffsetDoc;
      view.bitmapDimsDoc = tile.bitmapDimsDoc;
      view.dragTranslationDoc = tile.dragTranslationDoc;
      view.documentFromCachedDocument = tile.documentFromCachedDocument;
      view.isDragTarget = tile.isDragTarget;
      view.reusedPreviousTexture = true;
      view.contentHash = cachedIt->second.contentHash;
      tiles_.push_back(std::move(view));
      continue;
    }

    liveIds.insert(tile.id);

    CachedTextureEntry& entry = tileTextures_[tile.id];
    const bool needsUpload = entry.bitmap.empty() || entry.generation != tile.generation ||
                             entry.bitmapDimsPx != payload->dimensions;
    if (needsUpload) {
      entry.generation = tile.generation;
      entry.bitmapDimsPx = payload->dimensions;
      entry.contentHash = BitmapContentHash(*payload).value_or("");
      entry.bitmap = *payload;
    }
    entry.kind = tile.kind;

    DisplayTileView view;
    view.kind = tile.kind;
    view.layerEntity = tile.layerEntity;
    view.id = tile.id;
    view.generation = tile.generation;
    view.bitmapDimsPx = payload->dimensions;
    view.canvasOffsetDoc = tile.canvasOffsetDoc;
    view.bitmapDimsDoc = tile.bitmapDimsDoc;
    view.dragTranslationDoc = tile.dragTranslationDoc;
    view.documentFromCachedDocument = tile.documentFromCachedDocument;
    view.isDragTarget = tile.isDragTarget;
    view.reusedPreviousTexture = !needsUpload;
    view.contentHash = entry.contentHash;
    tiles_.push_back(std::move(view));
  }

  for (auto it = tileTextures_.begin(); it != tileTextures_.end();) {
    if (liveIds.find(it->first) == liveIds.end()) {
      it = tileTextures_.erase(it);
    } else {
      ++it;
    }
  }
}

std::optional<svg::RendererBitmap> EditorControlSession::HeadlessTextureCache::composeDisplayFrame(
    const DisplayFrameSnapshot& display, const Box2d& viewBox, const Vector2i& canvasSize) const {
  if (display.path != "tiles" || canvasSize.x <= 0 || canvasSize.y <= 0 ||
      viewBox.size().x <= 0.0 || viewBox.size().y <= 0.0) {
    return std::nullopt;
  }

  svg::Renderer renderer;
  renderer.beginFrame(svg::RenderViewport{
      .size = Vector2d(static_cast<double>(canvasSize.x), static_cast<double>(canvasSize.y)),
      .devicePixelRatio = 1.0,
  });

  const double pixelsPerDocX = static_cast<double>(canvasSize.x) / viewBox.size().x;
  const double pixelsPerDocY = static_cast<double>(canvasSize.y) / viewBox.size().y;
  const Transform2d canvasPixelsFromCanvasTransform =
      Transform2d::Translate(-viewBox.topLeft) *
      Transform2d::Scale(Vector2d(pixelsPerDocX, pixelsPerDocY));
  for (const DisplayTileView& tile : display.tiles) {
    const auto tileIt = tileTextures_.find(tile.id);
    if (tileIt == tileTextures_.end() || tileIt->second.bitmap.empty()) {
      continue;
    }

    const std::optional<PresentedTileQuad> tileQuad = ComputePresentedTileQuad(
        PresentedGeometryFromDisplayTile(tile), canvasPixelsFromCanvasTransform, std::nullopt);
    if (!tileQuad.has_value()) {
      continue;
    }
    const svg::RendererBitmap& bitmap = tileIt->second.bitmap;
    const std::optional<Transform2d> canvasPixelsFromTexture =
        ComputePresentedOutputFromTextureTransform(*tileQuad, bitmap.dimensions);
    if (!canvasPixelsFromTexture.has_value()) {
      continue;
    }

    renderer.setTransform(*canvasPixelsFromTexture);
    renderer.drawBitmap(
        bitmap, svg::ImageParams{
                    .targetRect =
                        Box2d(Vector2d::Zero(), Vector2d(static_cast<double>(bitmap.dimensions.x),
                                                         static_cast<double>(bitmap.dimensions.y))),
                });
  }

  renderer.endFrame();
  return renderer.takeSnapshot();
}

ToolCallResult EditorControlSession::renderFrameTool(const json& arguments) {
  std::string error;
  if (!ensureDocumentLoaded(&error)) {
    return MakeErrorResult(error);
  }
  (void)drainPendingWritebacks();

  ToolCallResult out;
  CaptureOptions capture;
  if (!ReadCaptureOptions(arguments, true, &capture, &error)) {
    return MakeErrorResult(error);
  }
  std::vector<CapturedRenderResult> renderResults;
  if (!renderCurrentFrame(&renderResults, &error)) {
    return MakeErrorResult(error);
  }
  out.body = json{
      {"ok", true},
      {"source", sourceStateJson()},
      {"selection", selectedElementJson()},
      {"stages", RenderResultsJson(renderResults, &out, capture, "render_frame")},
  };
  out.body["attached_image_count"] = out.images.size();
  return out;
}

ToolCallResult EditorControlSession::inspectorState(const json&) {
  std::string error;
  if (!ensureDocumentLoaded(&error)) {
    return MakeErrorResult(error);
  }
  (void)drainPendingWritebacks();
  if (!waitUntilIdle(&error)) {
    return MakeErrorResult(error);
  }
  // The editor refreshes the sidebar only while the render worker is idle; mirror that.
  inspector_.refreshSnapshot(app_);
  const std::optional<Box2d>& bounds = inspector_.inspectorBoundsForTesting();
  const std::optional<Transform2d>& parentFromEntity = inspector_.inspectorTransformForTesting();

  ToolCallResult out;
  out.body = json{
      {"ok", true},
      {"selection", selectedElementJson()},
      {"has_selection", inspector_.inspectorHasSelectionForTesting()},
      {"title", std::string(inspector_.inspectorTitleForTesting())},
      {"bounds_doc", bounds.has_value() ? BoxToJson(*bounds) : json(nullptr)},
      {"transform",
       parentFromEntity.has_value() ? TransformToJson(*parentFromEntity) : json(nullptr)},
  };
  return out;
}

ToolCallResult EditorControlSession::sessionState(const json&) {
  (void)drainPendingWritebacks();

  ToolCallResult out;
  out.body = json{
      {"ok", true},
      {"has_document", app_.hasDocument()},
      {"canvas", {{"width", canvasWidth_}, {"height", canvasHeight_}}},
      {"device_pixel_ratio", devicePixelRatio_},
      {"source", sourceStateJson()},
      {"selection", selectedElementJson()},
      {"worker_compositor_entity", EntityToJsonValue(renderWorker_.workerCompositorEntity())},
  };

  const auto state = renderWorker_.compositorState();
  out.body["compositor_state"] = json{
      {"active_hints_count", state.activeHintsCount},
      {"layer_count", state.layerCount},
      {"split_path_active", state.splitPathActive},
      {"split_static_layers_entity", EntityToJsonValue(state.splitStaticLayersEntity)},
      {"canvas_size", VectorToJson(state.canvasSize)},
      {"last_promote_refusal_reason", PromoteRefusalReasonName(state.lastPromoteRefusalReason)},
      {"last_promote_refusal_entity", EntityToJsonValue(state.lastPromoteRefusalEntity)},
  };

  if (app_.hasDocument()) {
    const svg::SVGDocument& document = app_.document().document();
    const auto diagnostics = svg::internal::CaptureRenderingDiagnostics(document);
    json dirtyEntities = json::array();
    for (const auto& dirty : diagnostics.dirtyEntities) {
      dirtyEntities.push_back(json{
          {"entity", EntityToJsonValue(dirty.entity)},
          {"flags", dirty.flags},
          {"names", dirty.names},
      });
    }
    json renderTreeState = nullptr;
    if (diagnostics.state.has_value()) {
      renderTreeState = json{
          {"has_been_built", diagnostics.state->hasBeenBuilt},
          {"needs_full_rebuild", diagnostics.state->needsFullRebuild},
          {"needs_full_style_recompute", diagnostics.state->needsFullStyleRecompute},
      };
    }
    out.body["render_tree"] = json{
        {"dirty_count", diagnostics.dirtyCount},
        {"dirty_entities", std::move(dirtyEntities)},
        {"state", std::move(renderTreeState)},
        {"truncated", diagnostics.dirtyCount > diagnostics.dirtyEntities.size()},
    };
    json renderInstances = json::array();
    for (const auto& instance : diagnostics.instances) {
      json styleJson = nullptr;
      if (instance.style.has_value()) {
        styleJson = json{
            {"display", instance.style->displayNone ? "none" : "other"},
            {"visibility", instance.style->visibility},
        };
      }
      renderInstances.push_back(json{
          {"entity", EntityToJsonValue(instance.entity)},
          {"label", instance.label},
          {"data_entity", EntityToJsonValue(instance.dataEntity)},
          {"data_label", instance.dataLabel},
          {"draw_order", instance.drawOrder},
          {"visible", instance.visible},
          {"style", std::move(styleJson)},
      });
    }
    out.body["render_instances"] = std::move(renderInstances);
    out.body["render_instances_count"] = diagnostics.instanceCount;
    out.body["render_instances_truncated"] =
        diagnostics.instanceCount > diagnostics.instances.size();
  } else {
    out.body["render_tree"] = nullptr;
    out.body["render_instances"] = json::array();
    out.body["render_instances_count"] = 0;
    out.body["render_instances_truncated"] = false;
  }

  json compositeTiles = json::array();
  int index = 0;
  for (const auto& tile : renderWorker_.compositorCompositeTiles()) {
    compositeTiles.push_back(CompositeTileSnapshotJson(tile, index++));
  }
  out.body["composite_tiles"] = std::move(compositeTiles);
  return out;
}

bool EditorControlSession::drainPendingWritebacks() {
  std::vector<EditorApp::CompletedTransformWriteback> transformWritebacks;
  if (auto completed = selectTool_->consumeCompletedDragWriteback(); completed.has_value()) {
    transformWritebacks.push_back(EditorApp::CompletedTransformWriteback{
        .target = std::move(completed->target),
        .transform = completed->transform,
        .sourceTransformAttributeValue = std::move(completed->sourceTransformAttributeValue),
    });
    for (auto& extra : completed->extras) {
      transformWritebacks.push_back(EditorApp::CompletedTransformWriteback{
          .target = std::move(extra.target),
          .transform = extra.transform,
          .sourceTransformAttributeValue = std::move(extra.sourceTransformAttributeValue),
      });
    }
  }
  for (auto& completed : app_.consumeTransformWritebacks()) {
    transformWritebacks.push_back(std::move(completed));
  }

  bool changed = false;
  if (app_.hasDocument() && app_.document().document().hasSourceStore()) {
    svg::SVGDocument& document = app_.document().document();
    for (const EditorApp::CompletedTransformWriteback& writeback : transformWritebacks) {
      std::optional<svg::SVGElement> element =
          resolveAttributeWritebackTarget(document, writeback.target);
      if (!element.has_value()) {
        continue;
      }

      if (writeback.restoreSourceTransformAttributeValue) {
        if (writeback.sourceTransformAttributeValue.has_value()) {
          (void)document.setElementAttribute(*element, "transform",
                                             *writeback.sourceTransformAttributeValue);
        } else {
          (void)document.removeElementAttribute(*element, "transform");
        }
      } else {
        const RcString serialized = serializeTransformForWriteback(
            writeback.sourceTransformAttributeValue, writeback.transform);
        if (std::string_view(serialized).empty()) {
          (void)document.removeElementAttribute(*element, "transform");
        } else {
          (void)document.setElementAttribute(*element, "transform", serialized);
        }
      }
      changed = true;
    }
  }

  const std::vector<EditorApp::CompletedElementRemoveWriteback> elementRemoveWritebacks =
      app_.consumeElementRemoveWritebacks();
  changed = changed || !elementRemoveWritebacks.empty();
  if (changed && app_.hasDocument()) {
    syncSourceTextFromDocumentIfChanged();
  }
  return changed;
}

bool EditorControlSession::renderCurrentFrame(std::vector<CapturedRenderResult>* results,
                                              std::string* error,
                                              const EditorRasterViewport& rasterViewport) {
  results->clear();
  if (!ensureDocumentLoaded(error)) {
    return false;
  }

  const std::optional<SelectTool::ActiveDragPreview> activePreview =
      selectTool_->activeDragPreview();
  const Entity selectedEntity = SelectedGraphicsEntity(app_);
  const bool isDisplayed = rasterViewport.outputSizePx == Vector2i::Zero();
  if (isDisplayed) {
    displayPresentation_.clearSettlingIfSelectionChanged(selectedEntity, activePreview.has_value());
  }

  RenderRequest request(renderer_, app_.document().document());
  request.captureCpuSnapshot = true;
  request.rasterViewport = rasterViewport;
  request.version = nextRenderVersion_++;
  request.documentGeneration = app_.document().documentGeneration();
  request.selectedElements = app_.selectedElements();
  request.geometryRevision = app_.document().nonTransformRevision();
  request.fontResourceRevision = app_.document().fontResourceRevision();
  request.structuralRemap = app_.document().consumePendingStructuralRemap();

  if (app_.selectedElement().has_value()) {
    request.selection = *app_.selectedElement();
    request.selectedEntity = selectedEntity;
  }

  if (activePreview.has_value()) {
    request.dragPreview = RenderRequest::DragPreview{
        .entity = activePreview->entity,
        .extraEntities = activePreview->extraEntities,
        .interactionKind = svg::compositor::InteractionHint::ActiveDrag,
        .translation = activePreview->translation,
        .documentFromCachedDocument = activePreview->documentFromCachedDocument,
        .dragGeneration = activePreview->dragGeneration,
    };
  } else if (request.selectedEntity != entt::null) {
    request.dragPreview = RenderRequest::DragPreview{
        .entity = request.selectedEntity,
        .interactionKind = svg::compositor::InteractionHint::Selection,
    };
  }

  renderWorker_.requestRender(request);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < deadline) {
    if (auto result = renderWorker_.pollResult(); result.has_value()) {
      results->push_back(captureRenderResult(std::move(*result), isDisplayed));
      // A completed render can leave a deferred first-frame cache warmup queued on the
      // worker. That warmup traverses the document from the worker thread, while the next
      // tool call mutates the DOM from this thread through `EditorApp::flushFrame()`, which
      // applies queued commands without taking document write access. The interactive shell
      // absorbs the deferred work in its idle frame loop and gates every flush on
      // `!isBusy()`; this session has no such loop, so a tool call must not return while
      // speculative worker work is still walking the registry.
      const auto warmupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
      while (renderWorker_.isBusy() && std::chrono::steady_clock::now() < warmupDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (renderWorker_.isBusy()) {
        *error = "timed out waiting for the deferred compositor warmup to settle";
        return false;
      }
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  *error = "timed out waiting for async render result";
  return false;
}

EditorControlSession::CapturedRenderResult EditorControlSession::captureRenderResult(
    RenderResult result, bool isDisplayed) {
  if (!isDisplayed) {
    // INVARIANT: The worker sends a tile's pixels once, so it must not count these tiles as
    // received.
    renderWorker_.discardUnpresentedResult(result);
    return CapturedRenderResult{
        .renderResult = std::move(result),
        .displayFrame = currentDisplayFrame(),
        .presentedBitmap = std::nullopt,
    };
  }
  DisplayFrameSnapshot displayFrame = recordDisplayFrame(result);
  std::optional<svg::RendererBitmap> presentedBitmap = composeDisplayFrameBitmap(displayFrame);
  return CapturedRenderResult{
      .renderResult = std::move(result),
      .displayFrame = std::move(displayFrame),
      .presentedBitmap = std::move(presentedBitmap),
  };
}

std::optional<svg::RendererBitmap> EditorControlSession::composeDisplayFrameBitmap(
    const DisplayFrameSnapshot& display) const {
  const Box2d fallback = Box2d::FromXYWH(0.0, 0.0, canvasWidth_, canvasHeight_);
  const Box2d viewBox = DocumentViewBoxOr(app_.document().document(), fallback);
  return displayTextures_.composeDisplayFrame(display, viewBox,
                                              Vector2i(canvasWidth_, canvasHeight_));
}

EditorControlSession::DisplayFrameSnapshot EditorControlSession::recordDisplayFrame(
    const RenderResult& result) {
  if (result.compositedPreview.has_value() && result.compositedPreview->valid()) {
    displayTextures_.uploadComposited(*result.compositedPreview);
    displayPresentation_.noteCachedTextures(
        result.compositedPreview->entity, result.version, app_.document().document().canvasSize(),
        DragPreviewFromRenderRequest(result.compositedPreview->representedDragPreview),
        result.capturedPresentation);
  }

  return currentDisplayFrame();
}

EditorControlSession::DisplayFrameSnapshot EditorControlSession::currentDisplayFrame() const {
  const std::optional<SelectTool::ActiveDragPreview> activePreview =
      selectTool_->activeDragPreview();
  const std::optional<SelectTool::ActiveDragPreview> displayedPreview =
      displayPresentation_.presentationPreview(activePreview);
  const CompositedPresentation::DiagnosticsSnapshot presentation =
      displayPresentation_.diagnostics();

  DisplayFrameSnapshot frame;
  frame.hasCachedTiles = presentation.hasCachedTextures;
  frame.cachedEntity = presentation.cachedEntity;
  frame.hasActiveDragPreview = activePreview.has_value();
  frame.activeDragPreview = activePreview;
  frame.displayedDragPreview = displayedPreview;
  frame.displayedEntity = displayedPreview.has_value() ? displayedPreview->entity : entt::null;
  if (!displayTextures_.tiles().empty()) {
    frame.path = "tiles";
    frame.tiles = displayTextures_.tiles();
  } else {
    frame.path = "empty";
  }

  const auto capture = displayPresentation_.capturedPresentation();
  if (capture != nullptr && activePreview.has_value() &&
      capture->identity().sameContent(activePreview->contentIdentity)) {
    const auto presentedDocumentFromCapturedDocument =
        ResolvePresentationTransform(capture->poses(), activePreview->poses);
    const bool allMovable = std::ranges::all_of(capture->selection(), [&](Entity entity) {
      return capture->canProject(entity) && std::ranges::any_of(frame.tiles, [&](const auto& tile) {
               return tile.layerEntity == entity;
             });
    });
    if (presentedDocumentFromCapturedDocument.has_value() && allMovable) {
      for (auto& tile : frame.tiles) {
        if (std::ranges::find(capture->selection(), tile.layerEntity) !=
            capture->selection().end()) {
          tile.documentFromCachedDocument =
              tile.documentFromCachedDocument * *presentedDocumentFromCapturedDocument;
          tile.dragTranslationDoc = tile.documentFromCachedDocument.translation();
        }
      }
    }
  }
  return frame;
}

namespace {

/// Largest width or height of a rendered raster, in pixels.
constexpr int kMaxRenderCanvasDimension = 8192;

/// Largest encoded reference file and largest decoded reference raster, in bytes. A render at the
/// largest canvas size fits.
constexpr std::size_t kMaxReferenceImageBytes =
    std::size_t{kMaxRenderCanvasDimension} * std::size_t{kMaxRenderCanvasDimension} * 4u;

/// Formats \ref kMaxReferenceImageBytes for an error message.
std::string ReferenceLimitText() {
  return std::to_string(kMaxReferenceImageBytes / (1024u * 1024u)) + " MiB";
}

std::optional<std::vector<std::uint8_t>> ReadReferenceFile(const std::string& path,
                                                           std::string* error) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    *error = "reference PNG is not a readable file: " + path;
    return std::nullopt;
  }
  const std::uintmax_t byteCount = std::filesystem::file_size(path, ec);
  if (ec || byteCount > kMaxReferenceImageBytes) {
    *error = "reference PNG file is larger than " + ReferenceLimitText() + ": " + path;
    return std::nullopt;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(byteCount));
  std::ifstream file(path, std::ios::binary);
  if (!file.read(reinterpret_cast<char*>(bytes.data()),  // NOLINT, allow reinterpret_cast.
                 static_cast<std::streamsize>(bytes.size()))) {
    *error = "failed to read reference PNG: " + path;
    return std::nullopt;
  }
  return bytes;
}

std::optional<svg::ImageResource> LoadReferenceImage(const std::string& path, std::string* error) {
  const std::optional<std::vector<std::uint8_t>> bytes = ReadReferenceFile(path, error);
  if (!bytes.has_value()) {
    return std::nullopt;
  }
  const std::optional<svg::details::RasterImageInfo> info =
      svg::details::InspectRasterImage(*bytes, kMaxReferenceImageBytes);
  if (!info.has_value()) {
    *error = "reference PNG is not a supported image or decodes to more than " +
             ReferenceLimitText() + ": " + path;
    return std::nullopt;
  }
  std::optional<svg::ImageResource> image =
      svg::details::DecodeRasterImage(*bytes, *info, kMaxReferenceImageBytes);
  if (!image.has_value()) {
    *error = "failed to decode reference PNG: " + path;
  }
  return image;
}

/// Copies the \p rect window of an RGBA image whose rows are \p rowBytes apart into tight rows.
std::vector<std::uint8_t> CropRgba(std::span<const std::uint8_t> pixels, std::size_t rowBytes,
                                   const PixelRect& rect) {
  const std::size_t tightRowBytes = static_cast<std::size_t>(rect.size.x) * 4u;
  const std::size_t leftBytes = static_cast<std::size_t>(rect.origin.x) * 4u;
  std::vector<std::uint8_t> cropped(tightRowBytes * static_cast<std::size_t>(rect.size.y));
  for (int row = 0; row < rect.size.y; ++row) {
    const std::span<const std::uint8_t> source = pixels.subspan(
        static_cast<std::size_t>(rect.origin.y + row) * rowBytes + leftBytes, tightRowBytes);
    std::ranges::copy(source, cropped.begin() + static_cast<std::ptrdiff_t>(
                                                    static_cast<std::size_t>(row) * tightRowBytes));
  }
  return cropped;
}

std::string ElementSelectorLabel(const svg::SVGElement& element) {
  return element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
    if (!element.id().empty()) {
      return "#" + std::string(element.id());
    }
    std::string label = element.tagName().toString();
    if (!element.className().empty()) {
      label += "." + std::string(element.className());
    }
    return label;
  });
}

bool BoxesOverlap(const Box2d& a, const Box2d& b) {
  return a.topLeft.x <= b.bottomRight.x && a.bottomRight.x >= b.topLeft.x &&
         a.topLeft.y <= b.bottomRight.y && a.bottomRight.y >= b.topLeft.y;
}

struct TileScore {
  int tx = 0;
  int ty = 0;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  int diffPixels = 0;
  double diffPercent = 0.0;
};

int ScoreSingleTile(const std::vector<std::uint8_t>& refPixels,
                    const std::vector<std::uint8_t>& actPixels, int imgWidth, int x0, int y0, int w,
                    int h, const pixelmatch::Options& options) {
  const PixelRect tile{.origin = Vector2i(x0, y0), .size = Vector2i(w, h)};
  const std::size_t rowBytes = static_cast<std::size_t>(imgWidth) * 4u;
  const std::vector<std::uint8_t> refTile = CropRgba(refPixels, rowBytes, tile);
  const std::vector<std::uint8_t> actTile = CropRgba(actPixels, rowBytes, tile);
  std::vector<std::uint8_t> diffTile(refTile.size(), 0);
  return pixelmatch::pixelmatch(refTile, actTile, diffTile, w, h, static_cast<std::size_t>(w),
                                options);
}

std::vector<TileScore> ScoreTiles(const std::vector<std::uint8_t>& refPixels,
                                  const std::vector<std::uint8_t>& actPixels, int width, int height,
                                  int tileSize, const pixelmatch::Options& options) {
  std::vector<TileScore> tiles;
  const int step = std::clamp(tileSize, 8, 512);
  for (int ty = 0; ty * step < height; ++ty) {
    const int y0 = ty * step;
    const int h = std::min(step, height - y0);
    for (int tx = 0; tx * step < width; ++tx) {
      const int x0 = tx * step;
      const int w = std::min(step, width - x0);
      const int diff = ScoreSingleTile(refPixels, actPixels, width, x0, y0, w, h, options);
      if (diff > 0) {
        const double pct = 100.0 * static_cast<double>(diff) / static_cast<double>(w * h);
        tiles.push_back(TileScore{tx, ty, x0, y0, w, h, diff, pct});
      }
    }
  }
  std::ranges::sort(
      tiles, [](const TileScore& a, const TileScore& b) { return a.diffPixels > b.diffPixels; });
  return tiles;
}

struct RenderToolOptions {
  int reqW = 0;
  int reqH = 0;
  std::string outputPngPath;
  std::string referencePngPath;
  std::string diffPngPath;
  std::optional<Box2d> referenceRect;  ///< Document rectangle that the reference covers.
  std::optional<Box2d> region;         ///< Document region to score.
  int tileSize = 64;
  int topTiles = 5;
  double threshold = 0.1;
  bool includeImage = false;
  std::vector<double> times;
};

/// Reference image for a comparison and the raster to render against it.
struct ComparisonReference {
  /// Decoded reference, or \c std::nullopt when the call compares nothing.
  std::optional<svg::ImageResource> image;
  /// Pixel grid of the reference, or a default viewport to render the document canvas.
  EditorRasterViewport rasterViewport;
};

/// Where a rendered frame lies in document space, and which of its pixels to report.
struct FrameGeometry {
  Transform2d rasterFromDocument;     ///< Maps document space to pixels of the whole raster.
  PixelRect pixels;                   ///< Reported pixels of the whole raster.
  bool reportsDocumentRects = false;  ///< True if results include document-space rectangles.
};

json RectToJson(const Box2d& rect) {
  return json{{"x", rect.topLeft.x},
              {"y", rect.topLeft.y},
              {"width", rect.width()},
              {"height", rect.height()}};
}

json RectToJson(const PixelRect& rect) {
  return json{
      {"x", rect.origin.x}, {"y", rect.origin.y}, {"width", rect.size.x}, {"height", rect.size.y}};
}

/// Labels of the elements whose bounds overlap a tile.
struct TileContributors {
  std::vector<std::string> labels;
  bool truncated = false;  ///< True if more elements overlap the tile than \ref labels holds.
};

TileContributors FindTileContributors(const svg::DonnerController::HitTestSnapshot* hitSnapshot,
                                      const Box2d& tileDocumentRect) {
  constexpr std::size_t kMaxContributors = 8;
  TileContributors contributors;
  if (hitSnapshot == nullptr) {
    return contributors;
  }
  std::unordered_set<std::string> seen;
  hitSnapshot->visitTargetBounds([&](const svg::SVGElement& element, const Box2d& elementBounds) {
    if (!BoxesOverlap(tileDocumentRect, elementBounds)) {
      return;
    }
    std::string label = ElementSelectorLabel(element);
    if (!seen.insert(label).second) {
      return;
    }
    if (contributors.labels.size() < kMaxContributors) {
      contributors.labels.push_back(std::move(label));
    } else {
      contributors.truncated = true;
    }
  });
  return contributors;
}

json AttributeWorstTiles(svg::SVGDocument& document, const std::vector<TileScore>& tiles,
                         const FrameGeometry& geometry, int topTiles) {
  const std::size_t limit =
      std::min(tiles.size(), static_cast<std::size_t>(std::clamp(topTiles, 1, 32)));
  const auto hitSnapshot = svg::DonnerController(document).captureHitTest();

  json worstTiles = json::array();
  for (std::size_t i = 0; i < limit; ++i) {
    const TileScore& tile = tiles[i];
    const PixelRect tilePixels{.origin = geometry.pixels.origin + Vector2i(tile.x, tile.y),
                               .size = Vector2i(tile.w, tile.h)};
    const Box2d tileDocumentRect = DocumentBoundsOfPixels(tilePixels, geometry.rasterFromDocument);
    TileContributors contributors = FindTileContributors(hitSnapshot.get(), tileDocumentRect);
    json tileJson{
        {"tx", tile.tx},
        {"ty", tile.ty},
        {"x", tilePixels.origin.x},
        {"y", tilePixels.origin.y},
        {"w", tile.w},
        {"h", tile.h},
        {"differing_pixels", tile.diffPixels},
        {"diff_pixel_percent", tile.diffPercent},
        {"contributors", std::move(contributors.labels)},
    };
    if (geometry.reportsDocumentRects) {
      tileJson["document_rect"] = RectToJson(tileDocumentRect);
      tileJson["contributors_truncated"] = contributors.truncated;
    }
    worstTiles.push_back(std::move(tileJson));
  }
  return worstTiles;
}

json ComputePixelmatchTileComparison(svg::SVGDocument& document, const svg::RendererBitmap& actual,
                                     const svg::ImageResource& reference,
                                     const FrameGeometry& geometry, const RenderToolOptions& opts,
                                     std::string* error) {
  if (actual.dimensions != Vector2i(reference.width, reference.height)) {
    *error = "reference PNG dimensions (" + std::to_string(reference.width) + "x" +
             std::to_string(reference.height) + ") do not match rendered frame (" +
             std::to_string(actual.dimensions.x) + "x" + std::to_string(actual.dimensions.y) + ")";
    return json();
  }
  const int width = geometry.pixels.size.x;
  const int height = geometry.pixels.size.y;
  const std::vector<std::uint8_t> referencePixels =
      CropRgba(reference.data, static_cast<std::size_t>(reference.width) * 4u, geometry.pixels);
  const std::vector<std::uint8_t> actualPixels =
      CropRgba(actual.pixels, BitmapRowBytes(actual), geometry.pixels);
  std::vector<std::uint8_t> diffRgba(actualPixels.size(), 0);
  pixelmatch::Options options;
  options.threshold = opts.threshold;
  options.includeAA = false;

  const int totalDiff = pixelmatch::pixelmatch(referencePixels, actualPixels, diffRgba, width,
                                               height, static_cast<std::size_t>(width), options);
  if (totalDiff < 0) {
    *error = "pixelmatch rejected image buffers";
    return json();
  }
  if (!opts.diffPngPath.empty()) {
    (void)svg::RendererImageIO::writeRgbaPixelsToPngFile(opts.diffPngPath.c_str(), diffRgba, width,
                                                         height, static_cast<std::size_t>(width));
  }
  const std::vector<TileScore> tiles =
      ScoreTiles(referencePixels, actualPixels, width, height, opts.tileSize, options);
  const double totalPixels = static_cast<double>(width) * static_cast<double>(height);
  json comparison{
      {"differing_pixels", totalDiff},
      {"total_pixels", width * height},
      {"diff_pixel_percent", 100.0 * static_cast<double>(totalDiff) / std::max(1.0, totalPixels)},
      {"threshold", opts.threshold},
      {"worst_tiles", AttributeWorstTiles(document, tiles, geometry, opts.topTiles)},
  };
  if (geometry.reportsDocumentRects) {
    comparison["region"] =
        json{{"pixel_rect", RectToJson(geometry.pixels)},
             {"document_rect",
              RectToJson(DocumentBoundsOfPixels(geometry.pixels, geometry.rasterFromDocument))}};
  }
  return comparison;
}

bool IsValidNonNegativeTime(const json& entry, double* valueOut) {
  if (!entry.is_number()) {
    return false;
  }
  const double value = entry.get<double>();
  if (!std::isfinite(value) || value < 0.0) {
    return false;
  }
  *valueOut = value;
  return true;
}

bool ParseRenderTimes(const json& arguments, double currentTimeSeconds, std::vector<double>* out,
                      std::string* error) {
  const auto it = arguments.find("times_seconds");
  if (it != arguments.end() && it->is_array()) {
    if (it->empty() || it->size() > 64u) {
      *error = "times_seconds must contain 1..64 timestamps";
      return false;
    }
    for (const json& entry : *it) {
      double value = 0.0;
      if (!IsValidNonNegativeTime(entry, &value)) {
        *error = "times_seconds entries must be non-negative numbers";
        return false;
      }
      out->push_back(value);
    }
    return true;
  }
  double t = currentTimeSeconds;
  if (!ReadOptionalDouble(arguments, "time_seconds", currentTimeSeconds, &t, error)) {
    return false;
  }
  if (!std::isfinite(t) || t < 0.0) {
    *error = "time_seconds must be a non-negative number";
    return false;
  }
  out->push_back(t);
  return true;
}

bool ReadRenderPathOptions(const json& arguments, bool allowFilesystemIo, RenderToolOptions* out,
                           std::string* error) {
  if (!ReadOptionalString(arguments, "output_png_path", "", &out->outputPngPath, error) ||
      !ReadOptionalString(arguments, "reference_png_path", "", &out->referencePngPath, error) ||
      !ReadOptionalString(arguments, "diff_png_path", "", &out->diffPngPath, error)) {
    return false;
  }
  const bool usesFiles =
      !out->outputPngPath.empty() || !out->referencePngPath.empty() || !out->diffPngPath.empty();
  if (usesFiles && !allowFilesystemIo) {
    *error = "filesystem I/O is disabled in this session";
    return false;
  }
  return true;
}

bool ValidateRenderNumericBounds(const RenderToolOptions& opts, std::string* error) {
  if (opts.reqW < 0 || opts.reqW > kMaxRenderCanvasDimension || opts.reqH < 0 ||
      opts.reqH > kMaxRenderCanvasDimension) {
    *error = "canvas_width and canvas_height must be within [1, 8192]";
    return false;
  }
  if (!std::isfinite(opts.threshold) || opts.threshold < 0.0 || opts.threshold > 1.0) {
    *error = "threshold must be a finite number in [0.0, 1.0]";
    return false;
  }
  return true;
}

bool ReadRenderNumericOptions(const json& arguments, RenderToolOptions* out, std::string* error) {
  if (!ReadOptionalInt(arguments, "canvas_width", 0, &out->reqW, error) ||
      !ReadOptionalInt(arguments, "canvas_height", 0, &out->reqH, error) ||
      !ReadOptionalInt(arguments, "tile_size", 64, &out->tileSize, error) ||
      !ReadOptionalInt(arguments, "top_tiles", 5, &out->topTiles, error) ||
      !ReadOptionalDouble(arguments, "threshold", 0.1, &out->threshold, error)) {
    return false;
  }
  return ValidateRenderNumericBounds(*out, error);
}

bool ReadOptionalDocumentRect(const json& arguments, std::string_view key,
                              std::optional<Box2d>* out, std::string* error) {
  const auto it = arguments.find(key);
  if (it == arguments.end() || it->is_null()) {
    return true;
  }
  std::vector<double> values;
  for (const char* member : {"x", "y", "width", "height"}) {
    if (it->is_object() && it->contains(member) && it->at(member).is_number()) {
      values.push_back(it->at(member).get<double>());
    }
  }
  if (values.size() != 4u || it->size() != 4u) {
    *error = std::string(key) + " must be an object with only numeric x, y, width and height";
    return false;
  }
  const Box2d rect = Box2d::FromXYWH(values[0], values[1], values[2], values[3]);
  if (!IsUsableDocumentRect(rect)) {
    *error = std::string(key) + " must be finite, non-empty and within 1e9 document units";
    return false;
  }
  *out = rect;
  return true;
}

/// Reads the arguments that place a comparison in document space. Call after the other options.
bool ReadComparisonRectOptions(const json& arguments, RenderToolOptions* out, std::string* error) {
  if (!ReadOptionalDocumentRect(arguments, "reference_rect", &out->referenceRect, error) ||
      !ReadOptionalDocumentRect(arguments, "region", &out->region, error)) {
    return false;
  }
  if (!out->referenceRect.has_value() && !out->region.has_value()) {
    return true;
  }
  if (out->referencePngPath.empty() || out->times.size() != 1u) {
    *error = "reference_rect and region need reference_png_path and a single timestamp";
    return false;
  }
  if (out->referenceRect.has_value() && (out->reqW > 0 || out->reqH > 0)) {
    *error = "reference_rect renders at the reference size; omit canvas_width and canvas_height";
    return false;
  }
  return true;
}

bool ParseRenderToolOptions(const json& arguments, double currentTimeSeconds,
                            bool allowFilesystemIo, RenderToolOptions* out, std::string* error) {
  if (!ReadRenderNumericOptions(arguments, out, error) ||
      !ReadRenderPathOptions(arguments, allowFilesystemIo, out, error) ||
      !ParseRenderTimes(arguments, currentTimeSeconds, &out->times, error) ||
      !ReadComparisonRectOptions(arguments, out, error)) {
    return false;
  }
  const bool defaultInclude =
      out->times.size() == 1u && out->outputPngPath.empty() && out->referencePngPath.empty();
  return ReadOptionalBool(arguments, "include_image", defaultInclude, &out->includeImage, error);
}

/// Locates a rendered frame of \p rasterSize in document space and picks the pixels to report.
bool ResolveFrameGeometry(const svg::SVGDocument& document, const RenderToolOptions& opts,
                          const EditorRasterViewport& rasterViewport, const Vector2i& rasterSize,
                          FrameGeometry* out, std::string* error) {
  out->rasterFromDocument = opts.referenceRect.has_value() ? rasterViewport.outputFromDocument
                                                           : document.canvasFromDocumentTransform();
  out->pixels = PixelRect{.origin = Vector2i::Zero(), .size = rasterSize};
  out->reportsDocumentRects = opts.referenceRect.has_value() || opts.region.has_value();
  if (!opts.region.has_value()) {
    return true;
  }
  if (!IsScaleAndTranslation(out->rasterFromDocument)) {
    *error = "region needs reference_rect when the root transform rotates or skews the document";
    return false;
  }
  const std::optional<PixelRect> pixels =
      PixelsCoveringRegion(*opts.region, out->rasterFromDocument, rasterSize);
  if (!pixels.has_value()) {
    *error = "region does not overlap the rendered raster";
    return false;
  }
  out->pixels = *pixels;
  return true;
}

svg::RendererBitmap CropBitmap(const svg::RendererBitmap& bitmap, const PixelRect& rect) {
  return svg::RendererBitmap{
      .dimensions = rect.size,
      .pixels = CropRgba(bitmap.pixels, BitmapRowBytes(bitmap), rect),
      .rowBytes = static_cast<std::size_t>(rect.size.x) * 4u,
      .alphaType = bitmap.alphaType,
  };
}

/// Writes and attaches the images that \p opts requests for \p bitmap.
bool ReportFrameBitmap(const svg::RendererBitmap& bitmap, const RenderToolOptions& opts,
                       std::size_t frameIndex, ToolCallResult* out, json* frameJson,
                       std::string* error) {
  (*frameJson)["bitmap"] = BitmapSummary(bitmap);
  if (!opts.outputPngPath.empty() && opts.times.size() == 1u) {
    const bool wrote = svg::RendererImageIO::writeRgbaPixelsToPngFile(
        opts.outputPngPath.c_str(), bitmap.pixels, bitmap.dimensions.x, bitmap.dimensions.y,
        bitmap.rowBytes / 4u);
    if (!wrote) {
      *error = "failed to write output PNG: " + opts.outputPngPath;
      return false;
    }
    (*frameJson)["output_png_path"] = opts.outputPngPath;
  }
  if (opts.includeImage) {
    json imageMeta;
    (void)AttachBitmapImage(out, "render_" + std::to_string(frameIndex), bitmap, false, &imageMeta);
    (*frameJson)["image"] = std::move(imageMeta);
  }
  return true;
}

bool FinalizeSingleRenderedFrame(svg::SVGDocument& document, const svg::RendererBitmap& bitmap,
                                 const RenderToolOptions& opts,
                                 const ComparisonReference& reference, std::size_t frameIndex,
                                 ToolCallResult* out, json* frameJson, std::string* error) {
  FrameGeometry geometry;
  if (!ResolveFrameGeometry(document, opts, reference.rasterViewport, bitmap.dimensions, &geometry,
                            error)) {
    return false;
  }
  const bool reported = opts.region.has_value()
                            ? ReportFrameBitmap(CropBitmap(bitmap, geometry.pixels), opts,
                                                frameIndex, out, frameJson, error)
                            : ReportFrameBitmap(bitmap, opts, frameIndex, out, frameJson, error);
  if (!reported) {
    return false;
  }
  if (reference.image.has_value() && opts.times.size() == 1u) {
    json comparison =
        ComputePixelmatchTileComparison(document, bitmap, *reference.image, geometry, opts, error);
    if (!error->empty()) {
      return false;
    }
    (*frameJson)["comparison"] = std::move(comparison);
  }
  return true;
}

/// Loads the reference that \p opts names, if any, and the raster that \ref
/// RenderToolOptions::referenceRect maps it to.
bool LoadComparisonReference(const RenderToolOptions& opts, ComparisonReference* out,
                             std::string* error) {
  if (opts.referencePngPath.empty()) {
    return true;
  }
  out->image = LoadReferenceImage(opts.referencePngPath, error);
  if (!out->image.has_value()) {
    return false;
  }
  if (!opts.referenceRect.has_value()) {
    return true;
  }
  const Vector2i rasterSize(out->image->width, out->image->height);
  if (rasterSize.x > kMaxRenderCanvasDimension || rasterSize.y > kMaxRenderCanvasDimension) {
    *error = "reference PNG must be at most 8192 pixels wide and high to use reference_rect";
    return false;
  }
  const std::optional<Transform2d> rasterFromDocument =
      RasterFromDocumentRect(*opts.referenceRect, rasterSize);
  if (!rasterFromDocument.has_value()) {
    *error = "reference_rect gives a scale outside 1e-6 to 1e6 pixels per document unit";
    return false;
  }
  out->rasterViewport = EditorRasterViewport{
      .documentRect = *opts.referenceRect,
      .outputSizePx = rasterSize,
      .semanticCanvasSizePx = rasterSize,
      .outputFromDocument = *rasterFromDocument,
  };
  return true;
}

void ApplyOptionalCanvasSize(svg::SVGDocument& document, int reqW, int reqH, int* canvasWidth,
                             int* canvasHeight) {
  if (reqW > 0 && reqH > 0) {
    *canvasWidth = reqW;
    *canvasHeight = reqH;
    document.setCanvasSize(*canvasWidth, *canvasHeight);
  }
}

}  // namespace

ToolCallResult EditorControlSession::renderTool(const json& arguments) {
  std::string error;
  if (!ensureDocumentLoaded(&error)) {
    return MakeErrorResult(error);
  }
  (void)drainPendingWritebacks();
  RenderToolOptions opts;
  ComparisonReference reference;
  if (!waitUntilIdle(&error) ||
      !ParseRenderToolOptions(arguments, currentTimeSeconds_, options_.allowFilesystemIo, &opts,
                              &error) ||
      !LoadComparisonReference(opts, &reference, &error)) {
    return MakeErrorResult(error);
  }
  ApplyOptionalCanvasSize(app_.document().document(), opts.reqW, opts.reqH, &canvasWidth_,
                          &canvasHeight_);

  ToolCallResult out;
  json framesJson = json::array();
  for (std::size_t i = 0; i < opts.times.size(); ++i) {
    const double t = opts.times[i];
    (void)app_.document().setAnimationTime(t);
    currentTimeSeconds_ = t;
    std::vector<CapturedRenderResult> renderResults;
    if (!renderCurrentFrame(&renderResults, &error, reference.rasterViewport) ||
        renderResults.empty()) {
      return MakeErrorResult(error.empty() ? "render produced an empty frame" : error);
    }
    const svg::RendererBitmap& bitmap = renderResults.back().renderResult.bitmap;
    json frameJson{{"time_seconds", t}};
    if (!FinalizeSingleRenderedFrame(app_.document().document(), bitmap, opts, reference, i, &out,
                                     &frameJson, &error)) {
      return MakeErrorResult(error);
    }
    framesJson.push_back(std::move(frameJson));
  }

  out.body = json{
      {"ok", true},
      {"canvas", {{"width", canvasWidth_}, {"height", canvasHeight_}}},
      {"frame_count", framesJson.size()},
      {"frames", std::move(framesJson)},
      {"attached_image_count", out.images.size()},
      {"source", sourceStateJson()},
  };
  return out;
}

}  // namespace donner::editor::mcp
