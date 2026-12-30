/// @file
/// Implementation of EditorShell's direct-to-framebuffer presentation seam.

#include "donner/editor/EditorShellPresentation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <utility>

#include "donner/css/Color.h"
#include "donner/editor/RenderPanePresenter.h"
#include "donner/editor/TracyWrapper.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/StrokeParams.h"

namespace donner::editor {

namespace {

double ElapsedMs(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
      .count();
}

}  // namespace

PresentedFrameTileGeometry PresentedGeometryFromTileView(const GlTextureCache::TileView& tile) {
  PresentedFrameTileGeometry geometry{
      .canvasOffsetDoc = tile.canvasOffsetDoc,
      .bitmapDimsDoc = tile.bitmapDimsDoc,
      .dragTranslationDoc = tile.dragTranslationDoc,
      .documentFromCachedDocument = tile.documentFromCachedDocument,
      .isDragTarget = tile.isDragTarget,
  };
  return geometry;
}

namespace {

/// Whether \p target has a texture with pixels to draw into.
bool CanDrawInto(const gui::EditorWindowWgpuRenderTarget& target) {
  return target.texture.isValid() && target.framebufferSizePx.x > 0 &&
         target.framebufferSizePx.y > 0;
}

Box2d FramebufferClipFromScreenBox(const Box2d& screenBox,
                                   const Vector2d& framebufferFromLogicalScale) {
  return RoundOutwardToWholePixels(Box2d(screenBox.topLeft * framebufferFromLogicalScale,
                                         screenBox.bottomRight * framebufferFromLogicalScale));
}

/// Push a clip in framebuffer pixels. A clip is composed with the current transform, and drawing a
/// tile leaves its texture transform active, so the transform is reset first.
void PushFramebufferClip(svg::RendererGeode& renderer, const Box2d& clipRect) {
  svg::ResolvedClip clip;
  clip.clipRect = clipRect;
  renderer.setTransform(Transform2d());
  renderer.pushClip(clip);
}

/// Draw one cached tile of the document.
/// @return Whether the tile has a texture and shows inside \p framebufferClipRect.
bool DrawTile(svg::RendererGeode& renderer, const GlTextureCache::TileView& tile,
              const Transform2d& framebufferFromDocument, const Box2d& framebufferClipRect) {
  if (tile.textureSnapshot == nullptr) {
    return false;
  }

  const std::optional<PresentedTileQuad> tileQuad = ComputePresentedTileQuad(
      PresentedGeometryFromTileView(tile), framebufferFromDocument, std::nullopt);
  if (!tileQuad.has_value() ||
      !PresentedTileQuadIntersectsScreenRect(*tileQuad, framebufferClipRect)) {
    return false;
  }

  const Vector2i textureSizePx = tile.textureSnapshot->dimensions();
  const std::optional<Transform2d> framebufferFromTexture =
      ComputePresentedOutputFromTextureTransform(*tileQuad, textureSizePx);
  if (!framebufferFromTexture.has_value()) {
    return false;
  }

  renderer.setTransform(*framebufferFromTexture);
  const Box2d targetRect(Vector2d::Zero(), Vector2d(static_cast<double>(textureSizePx.x),
                                                    static_cast<double>(textureSizePx.y)));
  renderer.drawTextureSnapshot(*tile.textureSnapshot, targetRect, tile.opacity);
  return true;
}

/// Draw the overview tiles of \p frame beside its active raster.
/// @param drawTile Draws one tile and returns whether it did.
/// @param cost Receives the number of overview tiles drawn and the time taken.
/// @return The clip that is left for the active tiles.
template <typename DrawTile>
Box2d DrawOverviewBesideActiveTiles(svg::RendererGeode& renderer, const FramePresentation& frame,
                                    const Box2d& framebufferClipRect,
                                    const Transform2d& framebufferFromDocument,
                                    const DrawTile& drawTile,
                                    FrameCostBreakdown::DirectPresentation& cost) {
  if (frame.overviewTiles().empty()) {
    return framebufferClipRect;
  }
  const auto start = std::chrono::steady_clock::now();
  const PresentedOverviewSplit split = SplitClipForOverview(
      framebufferClipRect, framebufferFromDocument.transformBox(frame.rasterDocumentRect()));
  for (const Box2d& overviewClipRect : split.overviewClips) {
    PushFramebufferClip(renderer, overviewClipRect);
    for (const GlTextureCache::TileView& tile : frame.overviewTiles()) {
      if (drawTile(tile)) {
        ++cost.overviewTileDrawCount;
      }
    }
    renderer.popClip();
  }
  cost.overviewTilesMs = ElapsedMs(start);
  return split.activeClip;
}

/// Draw the number of \p frame above its artboard, inside the open frame of \p renderer. The layout
/// is documented at \ref DrawDocumentPresentationToFramebuffer.
void DrawFrameNumber(svg::RendererGeode& renderer, const FramePresentation& frame,
                     const Vector2d& framebufferFromLogicalScale) {
  constexpr int kColumns = 8;
  constexpr int kBits = 12;
  constexpr int kCells = 2 * kBits;
  const Vector2d cellSize = Vector2d(16.0, 12.0) * framebufferFromLogicalScale;
  const Vector2d artboardCorner = frame.framebufferFromDocument(framebufferFromLogicalScale)
                                      .transformPosition(frame.viewport().documentViewBox.topLeft);
  const Vector2d corner = artboardCorner + Vector2d(148.0, -48.0) * framebufferFromLogicalScale;
  const Vector2d origin(std::round(corner.x), std::round(corner.y));

  const auto fillCells = [&](int column, int row, const Vector2d& cells, const css::RGBA& color) {
    svg::PaintParams paint;
    paint.fill = svg::PaintServer::Solid(css::Color(color));
    renderer.setPaint(paint);
    const Vector2d topLeft = origin + Vector2d(column, row) * cellSize;
    renderer.drawRect(Box2d(topLeft, topLeft + cells * cellSize), svg::StrokeParams{});
  };

  PushFramebufferClip(
      renderer, FramebufferClipFromScreenBox(frame.paneClipRect(), framebufferFromLogicalScale));
  fillCells(0, 0, Vector2d(kColumns, kCells / kColumns), css::RGBA(0, 0, 0, 255));
  for (int cell = 0; cell < kCells; ++cell) {
    const bool bit = ((frame.frameId() >> (cell % kBits)) & 1u) != 0;
    if (bit == (cell < kBits)) {
      fillCells(cell % kColumns, cell / kColumns, Vector2d(1.0, 1.0),
                css::RGBA(255, 255, 255, 255));
    }
  }
  renderer.popClip();
}

}  // namespace

FrameCostBreakdown::DirectPresentation DrawDocumentPresentationToFramebuffer(
    FramebufferCheckerboardRenderer& checkerboard, svg::RendererGeode& renderer,
    const gui::EditorWindowWgpuRenderTarget& target, const FramePresentation& frame,
    bool drawFrameNumber) {
  if (!frame.documentClipRect().has_value()) {
    return {};
  }
  const auto& imageClipRect = *frame.documentClipRect();

  FrameCostBreakdown::DirectPresentation cost;
  const auto totalStart = std::chrono::steady_clock::now();
  if (!CanDrawInto(target)) {
    return cost;
  }

  svg::RenderViewport renderViewport;
  renderViewport.size = Vector2d(static_cast<double>(target.framebufferSizePx.x),
                                 static_cast<double>(target.framebufferSizePx.y));
  renderViewport.devicePixelRatio = 1.0;

  const auto checkerboardStart = std::chrono::steady_clock::now();
  cost.checkerboardDrawCount =
      checkerboard.draw(target, imageClipRect, target.framebufferFromLogicalScale);
  cost.checkerboardMs = ElapsedMs(checkerboardStart);

  renderer.setTargetTexture(target.texture);
  renderer.setPreserveTargetOnBeginFrame(true);
  renderer.beginFrame(renderViewport);

  const Transform2d framebufferFromDocument =
      frame.framebufferFromDocument(target.framebufferFromLogicalScale);
  const Box2d framebufferClipRect =
      FramebufferClipFromScreenBox(imageClipRect, target.framebufferFromLogicalScale);

  const auto drawTile = [&](const GlTextureCache::TileView& tile) {
    return DrawTile(renderer, tile, framebufferFromDocument, framebufferClipRect);
  };

  const Box2d activeClipRect = DrawOverviewBesideActiveTiles(
      renderer, frame, framebufferClipRect, framebufferFromDocument, drawTile, cost);
  const auto activeTilesStart = std::chrono::steady_clock::now();
  PushFramebufferClip(renderer, activeClipRect);
  bool replacementPaintDrawn = false;
  for (const GlTextureCache::TileView& tile : frame.tiles()) {
    if (frame.replacementPaint().has_value() &&
        tile.layerEntity == frame.replacementPaint()->livePathPreview->entity) {
      if (!replacementPaintDrawn) {
        auto paint = *frame.replacementPaint();
        paint.canvasFromDoc = framebufferFromDocument;
        OverlayRenderer::drawChromeFromSnapshot(renderer, paint);
        replacementPaintDrawn = true;
      }
      continue;
    }
    if (drawTile(tile)) {
      ++cost.activeTileDrawCount;
    }
  }
  cost.activeTilesMs = ElapsedMs(activeTilesStart);

  renderer.popClip();
  if (drawFrameNumber) {
    DrawFrameNumber(renderer, frame, target.framebufferFromLogicalScale);
  }
  const auto rendererEndFrameStart = std::chrono::steady_clock::now();
  renderer.endFrame();
  cost.rendererEndFrameMs = ElapsedMs(rendererEndFrameStart);
  renderer.clearTargetTexture();
  cost.totalMs = ElapsedMs(totalStart);
  return cost;
}

double DrawImmediateChromeToFramebuffer(svg::RendererGeode& renderer,
                                        const gui::EditorWindowWgpuRenderTarget& target,
                                        const FramePresentation& frame) {
  const auto& paneClipRect = frame.paneClipRect();
  const auto& snapshot = frame.chrome();

  const auto start = std::chrono::steady_clock::now();
  if (!CanDrawInto(target)) {
    return 0.0;
  }

  svg::RenderViewport renderViewport;
  renderViewport.size = Vector2d(static_cast<double>(target.framebufferSizePx.x),
                                 static_cast<double>(target.framebufferSizePx.y));
  renderViewport.devicePixelRatio = 1.0;

  renderer.setTargetTexture(target.texture);
  renderer.setPreserveTargetOnBeginFrame(true);
  renderer.beginFrame(renderViewport);

  svg::ResolvedClip clip;
  clip.clipRect = FramebufferClipFromScreenBox(paneClipRect, target.framebufferFromLogicalScale);
  renderer.setTransform(Transform2d());
  renderer.pushClip(clip);

  OverlayRenderer::drawChromeFromSnapshot(renderer, [&] {
    auto placed = snapshot;
    placed.canvasFromDoc = frame.framebufferFromDocument(target.framebufferFromLogicalScale);
    return placed;
  }());

  renderer.popClip();
  renderer.endFrame();
  renderer.clearTargetTexture();
  return ElapsedMs(start);
}

FramebufferCheckerboardRenderer::FramebufferCheckerboardRenderer(
    std::shared_ptr<geode::GeodeDevice> device)
    : device_(std::move(device)) {}

std::optional<geode::CheckerboardScissorPx>
FramebufferCheckerboardRenderer::ScissorRectFromScreenBox(
    const Box2d& screenBox, const Vector2d& framebufferFromLogicalScale,
    const Vector2i& framebufferSizePx) {
  if (framebufferFromLogicalScale.x <= 0.0 || framebufferFromLogicalScale.y <= 0.0 ||
      framebufferSizePx.x <= 0 || framebufferSizePx.y <= 0) {
    return std::nullopt;
  }

  const double maxX = static_cast<double>(framebufferSizePx.x);
  const double maxY = static_cast<double>(framebufferSizePx.y);
  const double left =
      std::clamp(std::floor(screenBox.topLeft.x * framebufferFromLogicalScale.x), 0.0, maxX);
  const double top =
      std::clamp(std::floor(screenBox.topLeft.y * framebufferFromLogicalScale.y), 0.0, maxY);
  const double right =
      std::clamp(std::ceil(screenBox.bottomRight.x * framebufferFromLogicalScale.x), 0.0, maxX);
  const double bottom =
      std::clamp(std::ceil(screenBox.bottomRight.y * framebufferFromLogicalScale.y), 0.0, maxY);
  if (left >= right || top >= bottom) {
    return std::nullopt;
  }

  return geode::CheckerboardScissorPx{
      .x = static_cast<std::uint32_t>(left),
      .y = static_cast<std::uint32_t>(top),
      .width = static_cast<std::uint32_t>(right - left),
      .height = static_cast<std::uint32_t>(bottom - top),
  };
}

int FramebufferCheckerboardRenderer::draw(const gui::EditorWindowWgpuRenderTarget& target,
                                          const Box2d& imageClipRect,
                                          const Vector2d& framebufferFromLogicalScale) {
  if (device_ == nullptr || !target.texture.isValid()) {
    return 0;
  }

  const std::optional<geode::CheckerboardScissorPx> scissor = ScissorRectFromScreenBox(
      imageClipRect, framebufferFromLogicalScale, target.framebufferSizePx);
  if (!scissor.has_value()) {
    return 0;
  }

  // Appearance comes from the shared checkerboard constants, not from local
  // literals, so every surface that shows the checkerboard lands on identical
  // cells for the same document.
  static_assert(kFramebufferCheckerboardSize == geode::kTransparencyCheckerboardCellLogicalPx);
  geode::CheckerboardUnderlayParams params;
  params.devicePixelRatio = framebufferFromLogicalScale.x;
  params.cellSizeLogicalPx = kFramebufferCheckerboardSize;
  // The window framebuffer *is* the anchor: the pattern is fixed to the window
  // and the document slides over it, so the target's own origin is the anchor.
  params.originOffsetPx = Vector2d::Zero();
  params.scissorPx = scissor;

  gpu::Result<gpu::TextureDescriptor> descriptor =
      device_->runtimeDevice().textureDescriptor(target.texture);
  if (descriptor.hasError()) {
    return 0;
  }
  const Vector2i attachmentSizePx(static_cast<int>(descriptor.result().size.width),
                                  static_cast<int>(descriptor.result().size.height));
  if (attachmentSizePx != target.framebufferSizePx) {
    return 0;
  }

  // The document tiles are drawn on top of this in the same frame, so the
  // checkerboard overwrites the scissored region rather than blending under it.
  return checkerboardPass_.draw(*device_, target.texture, attachmentSizePx, params,
                                geode::GeodeCheckerboardPipeline::BlendMode::Replace)
             ? 1
             : 0;
}

}  // namespace donner::editor
