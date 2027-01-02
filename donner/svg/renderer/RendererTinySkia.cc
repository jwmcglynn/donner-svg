#include "donner/svg/renderer/RendererTinySkia.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Length.h"
#include "donner/base/MathUtils.h"
#include "donner/base/Utils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/RenderTargetComponent.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/core/ColorInterpolation.h"
#include "donner/svg/core/ShapeRendering.h"
#include "donner/svg/renderer/DashWork.h"
#ifdef DONNER_FILTERS_ENABLED
#include "donner/svg/renderer/FilterGraphExecutor.h"
#include "donner/svg/renderer/FilterRegionContext.h"
#endif
#include "donner/svg/renderer/ImageSampling.h"
#include "donner/svg/renderer/PaintLoss.h"
#include "donner/svg/renderer/PatternTile.h"
#include "donner/svg/renderer/PixelFormatUtils.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererImageIO.h"
#include "donner/svg/renderer/RendererTinySkiaCache.h"
#ifdef DONNER_TEXT_ENABLED
#include "donner/svg/renderer/OpenTypeSvgGlyphRenderer.h"
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/ColrGlyph.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/TextEngineHelpers.h"
#include "donner/svg/text/TextLayoutParams.h"
#include "donner/svg/text/TextPathWarp.h"
#endif
#include "tiny_skia/Painter.h"
#include "tiny_skia/Path.h"
#include "tiny_skia/PathBuilder.h"
#include "tiny_skia/Stroker.h"
#include "tiny_skia/filter/ColorSpace.h"
#include "tiny_skia/shaders/Shaders.h"

namespace donner::svg {

namespace {

tiny_skia::Mask MakeMaskCoverage(tiny_skia::Pixmap& pixmap, MaskType maskType,
                                 ColorInterpolation colorInterpolation) {
  if (maskType == MaskType::Luminance && colorInterpolation == ColorInterpolation::LinearRGB) {
    tiny_skia::filter::srgbToLinear(pixmap);
  }
  const tiny_skia::MaskType coverageMode =
      maskType == MaskType::Alpha ? tiny_skia::MaskType::Alpha : tiny_skia::MaskType::Luminance;
  return tiny_skia::Mask::fromPixmap(pixmap.view(), coverageMode);
}

std::optional<int> CheckedPixelDimension(double logicalDimension, double devicePixelRatio) {
  const double pixelDimension = logicalDimension * devicePixelRatio;
  if (!std::isfinite(logicalDimension) || !std::isfinite(devicePixelRatio) ||
      logicalDimension < 0.0 || devicePixelRatio <= 0.0 || !std::isfinite(pixelDimension) ||
      pixelDimension > static_cast<double>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }
  return static_cast<int>(pixelDimension);
}

tiny_skia::Transform toTinyTransform(const Transform2d& targetFromSource) {
  return tiny_skia::Transform::fromRow(
      NarrowToFloat(targetFromSource.data[0]), NarrowToFloat(targetFromSource.data[1]),
      NarrowToFloat(targetFromSource.data[2]), NarrowToFloat(targetFromSource.data[3]),
      NarrowToFloat(targetFromSource.data[4]), NarrowToFloat(targetFromSource.data[5]));
}

#ifdef DONNER_TEXT_ENABLED
std::optional<RendererTextMaterializationBudget::Cost> GlyphPredecodeCost(
    const FontManager::GlyphOutlineComplexity& complexity, std::size_t expansion = 1u) {
  const std::size_t kCommandCopiesPerVertex = 6u * expansion;
  const std::size_t kPointCopiesPerVertex = 9u * expansion;
  if (complexity.maximumVertices >
      std::numeric_limits<std::size_t>::max() / kPointCopiesPerVertex) {
    return std::nullopt;
  }
  const std::size_t commands = complexity.maximumVertices * kCommandCopiesPerVertex;
  const std::size_t points = complexity.maximumVertices * kPointCopiesPerVertex;
  if (commands > std::numeric_limits<std::size_t>::max() / sizeof(Path::Command) ||
      points > std::numeric_limits<std::size_t>::max() / sizeof(Vector2d)) {
    return std::nullopt;
  }
  const std::size_t commandBytes = commands * sizeof(Path::Command);
  const std::size_t pointBytes = points * sizeof(Vector2d);
  if (pointBytes > std::numeric_limits<std::size_t>::max() - commandBytes) {
    return std::nullopt;
  }
  return RendererTextMaterializationBudget::Cost{.uniqueOutlines = 1,
                                                 .commands = commands,
                                                 .points = points,
                                                 .bytes = commandBytes + pointBytes,
                                                 .decodeWork = complexity.work};
}

/// Whether any glyph of this text can be stroked: the element or one of its spans has a stroke
/// paint. Width alone is not evidence, since it defaults to 1 whether or not anything strokes.
bool TextMayStroke(const components::ComputedTextComponent& text,
                   const components::ResolvedPaintServer& elementStroke) {
  return !std::holds_alternative<PaintServer::None>(elementStroke) ||
         std::any_of(text.spans.begin(), text.spans.end(), [](const auto& span) {
           return !std::holds_alternative<PaintServer::None>(span.resolvedStroke);
         });
}
#endif

const Box2d kUnitPathBounds(Vector2d::Zero(), Vector2d(1, 1));
constexpr std::size_t kMaximumTinySkiaDashMeasureSteps = 1000000;

/// Dash work of dashing \p path with \p dash; see \ref DashWorkCounter::workUnits.
std::optional<std::size_t> EstimateDashWorkUnits(const tiny_skia::Path& path,
                                                 const tiny_skia::StrokeDash& dash) {
  DashWorkCounter counter{std::span<const float>(dash.array)};
  const std::span<const tiny_skia::Point> points = path.points();
  std::size_t pointIndex = 0;
  const auto takePoint = [&] {
    const tiny_skia::Point point = points[pointIndex++];
    return Vector2d(point.x, point.y);
  };
  for (const tiny_skia::PathVerb verb : path.verbs()) {
    switch (verb) {
      case tiny_skia::PathVerb::Move: counter.moveTo(takePoint()); break;
      case tiny_skia::PathVerb::Cubic: counter.lineTo(takePoint()); [[fallthrough]];
      case tiny_skia::PathVerb::Quad: counter.lineTo(takePoint()); [[fallthrough]];
      case tiny_skia::PathVerb::Line: counter.lineTo(takePoint()); break;
      case tiny_skia::PathVerb::Close: counter.closePath(); break;
    }
  }
  counter.endContour();
  return counter.workUnits();
}

/**
 * Charges the dash work of a path's stroke before the path is stroked.
 *
 * @param dash The stroke's dash, if any.
 * @param strokePath Returns the path to stroke. Called only for a dashed stroke.
 * @param drawBudget Charged, and rejected when the work is not admitted.
 * @return True when the path may be stroked.
 */
template <typename StrokePath>
bool ReserveTinyPathDashWork(const std::optional<tiny_skia::StrokeDash>& dash,
                             const StrokePath& strokePath, RendererDrawBudget& drawBudget) {
  if (drawBudget.rejected()) {
    return false;
  }
  return !dash.has_value() ||
         drawBudget.reserveDashWork(EstimateDashWorkUnits(strokePath(), *dash));
}

/**
 * The tiny-skia dash for `stroke-dasharray` lengths and a `stroke-dashoffset`: an odd-length
 * array is repeated once, as SVG specifies. Returns no dash when there are no lengths or tiny-skia
 * rejects the pattern.
 *
 * @param lengths Dash lengths in user units.
 * @param offset Dash offset in user units.
 * @param onlyZeroLengthGaps Set to whether every gap of the dash has zero length.
 */
std::optional<tiny_skia::StrokeDash> ToTinyStrokeDash(std::span<const double> lengths,
                                                      double offset, bool& onlyZeroLengthGaps) {
  onlyZeroLengthGaps = false;
  if (lengths.empty()) {
    return std::nullopt;
  }
  const int repeats = (lengths.size() & 1u) != 0u ? 2 : 1;
  std::vector<float> dashArray;
  dashArray.reserve(lengths.size() * repeats);
  for (int i = 0; i < repeats; ++i) {
    for (double dash : lengths) {
      dashArray.push_back(NarrowToFloat(dash));
    }
  }
  onlyZeroLengthGaps = true;
  for (std::size_t i = 1; i < dashArray.size(); i += 2) {
    if (dashArray[i] != 0.0f) {
      onlyZeroLengthGaps = false;
      break;
    }
  }
  return tiny_skia::StrokeDash::create(std::move(dashArray), NarrowToFloat(offset));
}

/// \ref ToTinyStrokeDash for a stroke's dash array and offset.
std::optional<tiny_skia::StrokeDash> ToTinyStrokeDash(const StrokeParams& stroke,
                                                      bool& onlyZeroLengthGaps) {
  return ToTinyStrokeDash(stroke.dashArray, stroke.dashOffset, onlyZeroLengthGaps);
}

/// Whether \p lengths stand for dashes, but \p dash has none because a value does not fit in
/// floats. The stroke is solid then.
bool LosesDashes(const std::optional<tiny_skia::StrokeDash>& dash,
                 std::span<const double> lengths) {
  return !dash.has_value() && StrokeStyle::DescribesDashes(lengths);
}

bool HasOpenDashSeam(const std::optional<tiny_skia::StrokeDash>& dash,
                     bool dashHasOnlyZeroLengthGaps) {
  return dash.has_value() && dashHasOnlyZeroLengthGaps;
}

#ifdef DONNER_TEXT_ENABLED
/// Map decoded bitmap texels through their bearing and scale, then rotate about the glyph origin.
Transform2d ComputeDeviceFromBitmapGlyph(const TextGlyph& glyph,
                                         const TextBackend::BitmapGlyph& bitmap,
                                         const Transform2d& deviceFromLocal) {
  return text_engine_detail::computeLocalFromBitmapGlyph(glyph, bitmap) * deviceFromLocal;
}

/// \ref AdmitBitmapGlyph for this renderer, whose draw budget a failed admission also rejects.
std::optional<TextBackend::BitmapGlyph> AdmitTinyBitmapGlyph(
    TextEngine& textEngine, FontHandle font, int glyphIndex, float scale,
    RendererTextMaterializationBudget& materializationBudget, RendererDrawBudget& drawBudget) {
  bool rejected = false;
  auto bitmap =
      AdmitBitmapGlyph(textEngine, font, glyphIndex, scale, materializationBudget, rejected);
  if (rejected) {
    drawBudget.reject();
  }
  return bitmap;
}

void FillTinyTextRun(tiny_skia::MutablePixmapView& pixmap, std::span<const tiny_skia::Path> glyphs,
                     const tiny_skia::Paint& paint, const tiny_skia::Transform& transform,
                     const tiny_skia::Mask* mask, const RendererDrawBudget& drawBudget);

/**
 * Charges the dash work of a text run's glyph paths, the whole run before any of it is stroked, as
 * a dashed path's work is charged before it is stroked.
 *
 * @param dash The run's stroke dash, if any.
 * @param paths The run's glyph paths.
 * @param drawBudget Charged, and rejected when the work is not admitted.
 * @return True when the run may be stroked.
 */
bool ReserveTinyRunDashWork(const std::optional<tiny_skia::StrokeDash>& dash,
                            std::span<const tiny_skia::Path> paths,
                            RendererDrawBudget& drawBudget) {
  return !dash.has_value() || std::ranges::all_of(paths, [&](const tiny_skia::Path& path) {
    return drawBudget.reserveDashWork(EstimateDashWorkUnits(path, *dash));
  });
}

/**
 * Fills a text run's glyph paths one by one. A run drawn after the draw budget was rejected, such
 * as a stroke-first run whose stroke rejected it, draws no fill, as a path's fill does not reach
 * the frame after its stroke is rejected.
 */
void FillTinyTextRun(tiny_skia::MutablePixmapView& pixmap, std::span<const tiny_skia::Path> glyphs,
                     const tiny_skia::Paint& paint, const tiny_skia::Transform& transform,
                     const tiny_skia::Mask* mask, const RendererDrawBudget& drawBudget) {
  if (drawBudget.rejected()) {
    return;
  }
  for (const tiny_skia::Path& glyph : glyphs) {
    tiny_skia::Painter::fillPath(pixmap, glyph, paint, tiny_skia::FillRule::Winding, transform,
                                 mask);
  }
}

struct TinyColrLayer {
  Path path;
  std::optional<css::RGBA> color;
  double foregroundAlpha = 1.0;
  std::optional<InlineGradient> gradient;  ///< Fills the layer instead of \ref color.
  Transform2d localFromGradient;           ///< Transform of \ref gradient.
};

struct TinyColorGlyphOccurrence {
  std::shared_ptr<const PreparedOpenTypeSvgGlyph> svg;
  /// Color layers to draw. A color glyph can have none that are visible.
  std::optional<std::vector<TinyColrLayer>> colrLayers;
  std::optional<TextBackend::BitmapGlyph> bitmap;
};

using TinyColorGlyphRun = std::vector<std::optional<TinyColorGlyphOccurrence>>;

enum class TinyColorGlyphResult {
  NoColorResource,
  Queued,
  Aborted,
};

/// Charge the copy of the gradient of \p layer to \p budget, if it has one.
/// @return Whether the layer may be prepared.
bool ReserveColrGradientStops(RendererTextMaterializationBudget& budget,
                              const ColrGlyphLayer& layer) {
  return !layer.gradient || budget.reserveGradientStops(layer.gradient->stops.size());
}

template <typename AdmitPredecodeFn, typename AdmitPlacedFn>
std::optional<std::vector<TinyColrLayer>> PrepareTinyColrLayers(
    const FontManager& fontManager, TextEngine& textEngine, const TextRun& run,
    const TextGlyph& glyph, const GlyphFaceScale& face, const Transform2d& localFromGlyph,
    ColrGlyphReader& colrReader, RendererTextMaterializationBudget& budget,
    AdmitPredecodeFn&& admitPredecode, AdmitPlacedFn&& admitPlaced, bool& rejected) {
  const auto colrLayers =
      colrReader.read(fontManager, face.font, glyph.glyphIndex, budget, rejected);
  if (!colrLayers) {
    return std::nullopt;
  }
  const float glyphScale = face.scale * glyph.fontSizeScale;
  std::vector<TinyColrLayer> built;
  built.reserve(colrLayers->size());
  for (const ColrGlyphLayer& layer : *colrLayers) {
    bool hasComplexity = false;
    if (!ReserveColrGradientStops(budget, layer) || !admitPredecode(layer, hasComplexity)) {
      rejected = true;
      return std::nullopt;
    }
    Path layerPath = TransformPath(
        textEngine.colrLayerOutline(
            face.font, layer, glyphScale, glyph.allowSyntheticOblique, run.fontVariationSettings,
            [&budget](std::size_t clipWork) { return budget.reserve({.decodeWork = clipWork}); }),
        localFromGlyph);
    // INVARIANT: The complexity of the outline does not cover what clipping adds to the path.
    if (budget.rejected() || !admitPlaced(hasComplexity && layer.clipBoxes.empty(), layerPath)) {
      rejected = true;
      return std::nullopt;
    }
    if (layerPath.empty()) {
      continue;
    }
    const Transform2d localFromGradient =
        textEngine.colrLayerPixelFromGradient(
            face.font, layer, glyphScale, glyph.allowSyntheticOblique, run.fontVariationSettings) *
        localFromGlyph;
    built.push_back(TinyColrLayer{std::move(layerPath), layer.color, layer.foregroundAlpha,
                                  layer.gradient, localFromGradient});
  }
  return built;
}

/// Color of a text fill, or `std::nullopt` if the text has no fill or the fill is not one color.
std::optional<css::RGBA> TinyFillColor(const std::optional<tiny_skia::Paint>& fillPaint) {
  const auto* color = fillPaint ? std::get_if<tiny_skia::Color>(&fillPaint->shader) : nullptr;
  if (color == nullptr) {
    return std::nullopt;
  }
  const tiny_skia::ColorU8 bytes = color->toColorU8();
  return css::RGBA(bytes.red(), bytes.green(), bytes.blue(), bytes.alpha());
}

template <typename MakeSolidPaint, typename MakeGradientPaint, typename ConvertPath>
void DrawTinyColrLayers(tiny_skia::MutablePixmapView& pixmap, std::span<const TinyColrLayer> layers,
                        const std::optional<tiny_skia::Paint>& fillPaint,
                        const tiny_skia::Transform& fillTransform, const tiny_skia::Mask* mask,
                        const RendererDrawBudget& drawBudget, double opacity,
                        MakeSolidPaint&& makeSolidPaint, MakeGradientPaint&& makeGradientPaint,
                        ConvertPath&& convertPath) {
  for (const TinyColrLayer& layer : layers) {
    const tiny_skia::Path tinyLayerPath = convertPath(layer.path);
    const std::span<const tiny_skia::Path> onePath(&tinyLayerPath, 1);
    if (layer.gradient) {
      const std::optional<tiny_skia::Paint> layerPaint = makeGradientPaint(
          ResolveColrGradientColors(*layer.gradient, TinyFillColor(fillPaint), opacity),
          layer.localFromGradient);
      if (layerPaint) {
        FillTinyTextRun(pixmap, onePath, *layerPaint, fillTransform, mask, drawBudget);
      }
    } else if (layer.color) {
      css::RGBA rgba = *layer.color;
      rgba.a = static_cast<uint8_t>(
          std::lround(static_cast<double>(rgba.a) * std::clamp(opacity, 0.0, 1.0)));
      if (rgba.a == 0) {
        continue;
      }
      const tiny_skia::Paint layerPaint = makeSolidPaint(rgba);
      FillTinyTextRun(pixmap, onePath, layerPaint, fillTransform, mask, drawBudget);
    } else if (fillPaint && layer.foregroundAlpha > 0.0) {
      tiny_skia::Paint layerPaint = *fillPaint;
      tiny_skia::applyShaderOpacity(layerPaint.shader,
                                    NarrowToFloat(std::clamp(layer.foregroundAlpha, 0.0, 1.0)));
      FillTinyTextRun(pixmap, onePath, layerPaint, fillTransform, mask, drawBudget);
    }
  }
}

template <typename AdmitPredecodeFn, typename AdmitPlacedFn>
TinyColorGlyphResult PrepareTinyColorGlyph(
    RendererInterface& renderer, Registry& registry, FontManager& fontManager,
    TextEngine& textEngine, const TextRun& run, const TextGlyph& glyph, const GlyphFaceScale& face,
    float spanFontSizePx, std::size_t glyphIndex, const Transform2d& deviceFromLocal,
    const OpenTypeSvgGlyphContextPaint& contextPaint,
    RendererTextMaterializationBudget& materializationBudget, RendererDrawBudget& drawBudget,
    const std::function<bool()>& shouldCancel, OpenTypeSvgGlyphTextCache& svgGlyphs,
    ColrGlyphReader& colrReader, AdmitPredecodeFn&& admitPredecode, AdmitPlacedFn&& admitPlaced,
    TinyColorGlyphRun& colorGlyphs) {
  if (run.stretchedTextPath) {
    return TinyColorGlyphResult::NoColorResource;
  }
  const Transform2d localFromGlyph = OpenTypeSvgGlyphPlacementTransform(glyph);
  auto prepared =
      svgGlyphs.prepare(renderer, registry, fontManager, face.font, glyph.glyphIndex,
                        spanFontSizePx * glyph.fontSizeScale, localFromGlyph * deviceFromLocal,
                        contextPaint, materializationBudget, shouldCancel);
  if (shouldCancel && shouldCancel()) {
    return TinyColorGlyphResult::Aborted;
  }
  if (prepared) {
    colorGlyphs[glyphIndex] = TinyColorGlyphOccurrence{
        .svg = std::move(prepared), .colrLayers = std::nullopt, .bitmap = std::nullopt};
    return TinyColorGlyphResult::Queued;
  }
  bool colrRejected = false;
  auto colr =
      PrepareTinyColrLayers(fontManager, textEngine, run, glyph, face, localFromGlyph, colrReader,
                            materializationBudget, admitPredecode, admitPlaced, colrRejected);
  if (colrRejected) {
    drawBudget.reject();
    return TinyColorGlyphResult::Aborted;
  }
  if (colr) {
    colorGlyphs[glyphIndex] = TinyColorGlyphOccurrence{
        .svg = nullptr, .colrLayers = std::move(colr), .bitmap = std::nullopt};
    return TinyColorGlyphResult::Queued;
  }

  const float glyphScale = face.scale * glyph.fontSizeScale;
  auto bitmap = AdmitTinyBitmapGlyph(textEngine, face.font, glyph.glyphIndex, glyphScale,
                                     materializationBudget, drawBudget);
  if (drawBudget.rejected()) {
    return TinyColorGlyphResult::Aborted;
  }
  if (bitmap) {
    colorGlyphs[glyphIndex] = TinyColorGlyphOccurrence{
        .svg = nullptr, .colrLayers = std::nullopt, .bitmap = std::move(bitmap)};
    return TinyColorGlyphResult::Queued;
  }
  return TinyColorGlyphResult::NoColorResource;
}

template <typename MakeBitmapPaint, typename MakeSolidPaint, typename MakeGradientPaint,
          typename ConvertPath>
void PaintTinyTextRunWithColorGlyphs(
    RendererInterface& renderer, tiny_skia::MutablePixmapView& pixmap,
    std::span<const tiny_skia::Path> paths, std::span<const std::size_t> outlineGlyphIndices,
    TinyColorGlyphRun& colorGlyphs, std::span<const TextGlyph> glyphs,
    const std::optional<tiny_skia::Paint>& fillPaint, const tiny_skia::Transform& fillTransform,
    const tiny_skia::Mask* mask, const RendererDrawBudget& drawBudget, double opacity,
    const Transform2d& deviceFromLocal, MakeBitmapPaint&& makeBitmapPaint,
    MakeSolidPaint&& makeSolidPaint, MakeGradientPaint&& makeGradientPaint,
    ConvertPath&& convertPath) {
  const auto drawResources = [&](std::size_t first, std::size_t end) {
    for (std::size_t glyphIndex = first; glyphIndex < end; ++glyphIndex) {
      std::optional<TinyColorGlyphOccurrence>& color = colorGlyphs[glyphIndex];
      if (!color || opacity <= 0.0) {
        continue;
      }
      const TextGlyph& glyph = glyphs[glyphIndex];
      if (color->svg) {
        (void)DrawPreparedOpenTypeSvgGlyph(renderer, *color->svg,
                                           OpenTypeSvgGlyphPlacementTransform(glyph), opacity);
        continue;
      }
      if (color->colrLayers) {
        DrawTinyColrLayers(pixmap, *color->colrLayers, fillPaint, fillTransform, mask, drawBudget,
                           opacity, makeSolidPaint, makeGradientPaint, convertPath);
        continue;
      }
      TextBackend::BitmapGlyph& bitmap = *color->bitmap;
      auto maybePixmap = tiny_skia::Pixmap::fromVec(
          std::move(bitmap.rgbaPixels), tiny_skia::IntSize(static_cast<uint32_t>(bitmap.width),
                                                           static_cast<uint32_t>(bitmap.height)));
      if (!maybePixmap) {
        continue;
      }
      const Transform2d deviceFromBitmap =
          ComputeDeviceFromBitmapGlyph(glyph, bitmap, deviceFromLocal);
      tiny_skia::PixmapPaint bitmapPaint = makeBitmapPaint();
      bitmapPaint.opacity = NarrowToFloat(opacity);
      bitmapPaint.blendMode = tiny_skia::BlendMode::SourceOver;
      tiny_skia::Painter::drawPixmap(pixmap, 0, 0, maybePixmap->view(), bitmapPaint,
                                     toTinyTransform(deviceFromBitmap), mask);
    }
    return true;
  };
  const auto drawOutline = [&](std::size_t outline) {
    if (fillPaint) {
      FillTinyTextRun(pixmap, paths.subspan(outline, 1), *fillPaint, fillTransform, mask,
                      drawBudget);
    }
  };
  (void)PaintTextGlyphFillInOrder(glyphs.size(), outlineGlyphIndices, drawResources, drawOutline);
}

/// One path per text chunk, holding every contour of that chunk's glyph paths; chunks without
/// contours are left out.
/// @param paths A run's glyph paths, in order.
/// @param chunks The run's text chunks over \p paths.
std::vector<tiny_skia::Path> JoinTinyPathsByChunk(std::span<const tiny_skia::Path> paths,
                                                  const TextChunkRanges& chunks) {
  std::vector<tiny_skia::Path> joined;
  for (const auto& [begin, end] : chunks.ranges(paths.size())) {
    tiny_skia::PathBuilder builder;
    for (const tiny_skia::Path& path : paths.subspan(begin, end - begin)) {
      builder.pushPath(path);
    }
    if (std::optional<tiny_skia::Path> chunk = builder.finish()) {
      joined.push_back(std::move(*chunk));
    }
  }
  return joined;
}

/**
 * Whether the stroke of \p glyph can reach the \p width x \p height target: its bounds, grown
 * by the farthest a join or cap can reach from the outline, mapped by \p transform. A miter join
 * reaches half the width times the miter limit, a square cap half the width times the square root
 * of two, and anything else half the width. A glyph whose mapped bounds are not finite is kept.
 */
bool TinyStrokeMayReachTarget(const tiny_skia::Path& glyph, const tiny_skia::Stroke& stroke,
                              const tiny_skia::Transform& transform, float width, float height) {
  const bool miter = stroke.lineJoin == tiny_skia::LineJoin::Miter;
  const float joinReach = miter ? std::max(stroke.miterLimit, 1.0f) : 1.0f;
  const float capReach =
      stroke.lineCap == tiny_skia::LineCap::Square ? std::numbers::sqrt2_v<float> : 1.0f;
  const float reach = 0.5f * stroke.width * std::max(joinReach, capReach);
  const tiny_skia::Rect bounds = glyph.bounds();
  std::array<tiny_skia::Point, 4> corners = {
      tiny_skia::Point::fromXY(bounds.left() - reach, bounds.top() - reach),
      tiny_skia::Point::fromXY(bounds.right() + reach, bounds.top() - reach),
      tiny_skia::Point::fromXY(bounds.right() + reach, bounds.bottom() + reach),
      tiny_skia::Point::fromXY(bounds.left() - reach, bounds.bottom() + reach)};
  transform.mapPoints(corners);
  if (!std::ranges::all_of(corners, [](const tiny_skia::Point& corner) {
        return std::isfinite(corner.x) && std::isfinite(corner.y);
      })) {
    return true;
  }
  const auto [left, right] = std::ranges::minmax(
      corners | std::views::transform([](const tiny_skia::Point& corner) { return corner.x; }));
  const auto [top, bottom] = std::ranges::minmax(
      corners | std::views::transform([](const tiny_skia::Point& corner) { return corner.y; }));
  // A pixel of margin keeps anti-aliased edges that touch the target.
  return !(right < -1.0f || bottom < -1.0f || left > width + 1.0f || top > height + 1.0f);
}

/// Copies of an expanded stroke outline that are alive at once while it is drawn: the expansion
/// itself, the joined chunk path, the fill's transformed copy, and the scan converter's edge list,
/// which is about one more.
constexpr std::size_t kTextStrokeExpansionCopies = 4;

/// Expanded stroke outlines of one text chunk, ready to fill as one path.
struct TinyTextChunkExpansion {
  std::vector<tiny_skia::Path> pieces;  ///< Expanded outlines, in order.
  std::size_t points = 0;               ///< Points across \ref pieces.
  std::size_t verbs = 0;                ///< Verbs across \ref pieces.
  bool rejected = false;                ///< Whether a charge or the chunk cap failed.

  /// The pieces joined into one path, or none when there is nothing to fill.
  [[nodiscard]] std::optional<tiny_skia::Path> join() const {
    tiny_skia::PathBuilder joined;
    joined.reserve(verbs, points);
    for (const tiny_skia::Path& piece : pieces) {
      joined.pushPath(piece);
    }
    return joined.finish();
  }
};

/**
 * Charges an expanded stroke outline to \p textBudget, \ref kTextStrokeExpansionCopies times
 * over, and adds it to \p expansion; marks \p expansion rejected when the charge fails.
 */
void KeepTinyStrokeExpansion(tiny_skia::Path expanded, TinyTextChunkExpansion& expansion,
                             RendererTextMaterializationBudget& textBudget) {
  const std::size_t points = expanded.points().size();
  const std::size_t verbs = expanded.verbs().size();
  constexpr std::size_t kCopies = kTextStrokeExpansionCopies;
  if (!textBudget.reserve({.commands = verbs * kCopies,
                           .points = points * kCopies,
                           .bytes = (points * sizeof(tiny_skia::Point) + verbs) * kCopies})) {
    expansion.rejected = true;
    return;
  }
  expansion.points += points;
  expansion.verbs += verbs;
  expansion.pieces.push_back(std::move(expanded));
}

/**
 * Expands the stroke of \p piece under \p limits, charging what the stroke took through
 * \p charge, then charges the expansion to the text budget before it is kept (see
 * \ref KeepTinyStrokeExpansion).
 *
 * @param contourDirections Directions of the dashes that \p piece consists of, or empty.
 * @return False when a limit or a charge stopped it; \p expansion is then marked rejected.
 */
template <typename Charge>
bool ExpandTinyStrokePiece(const tiny_skia::Path& piece, const tiny_skia::Stroke& stroke,
                           float resScale, tiny_skia::StrokeLimits& limits, const Charge& charge,
                           TinyTextChunkExpansion& expansion,
                           RendererTextMaterializationBudget& textBudget,
                           std::uint64_t& limitedStrokes,
                           std::span<const tiny_skia::Point> contourDirections = {}) {
  ++limitedStrokes;
  std::optional<tiny_skia::Path> expanded =
      piece.stroke(stroke, resScale, &limits, contourDirections);
  if (!charge(limits)) {
    expansion.rejected = true;
    return false;
  }
  if (expanded.has_value()) {
    KeepTinyStrokeExpansion(std::move(*expanded), expansion, textBudget);
  }
  return !expansion.rejected;
}

/**
 * Expands the strokes of one text chunk's glyphs, each piece bounded by the limits \p newLimits
 * returns and charged through \p charge (see \ref ExpandTinyStrokePiece). Stroking a path strokes
 * its contours independently, so filling the kept pieces together equals stroking the joined
 * chunk. An undashed chunk is expanded glyph by glyph. A dashed chunk is dashed whole, as the
 * rasterizer dashes a path, and its dashes are expanded as one piece under the same limits as
 * the dash's measurement. A chunk none of whose glyph strokes can reach the target is not dashed
 * or expanded at all; otherwise every glyph is, because the CPU rasterizer's coverage of one
 * contour depends on the other contours of the path it fills, so leaving a glyph out would change
 * the edges of the others.
 */
template <typename NewLimits, typename Charge>
TinyTextChunkExpansion ExpandTinyTextChunkStroke(std::span<const tiny_skia::Path> glyphs,
                                                 const tiny_skia::Stroke& stroke,
                                                 const tiny_skia::Transform& transform,
                                                 float resScale, float width, float height,
                                                 const NewLimits& newLimits, const Charge& charge,
                                                 RendererTextMaterializationBudget& textBudget,
                                                 std::uint64_t& limitedStrokes) {
  TinyTextChunkExpansion expansion;
  if (std::ranges::none_of(glyphs, [&](const tiny_skia::Path& glyph) {
        return TinyStrokeMayReachTarget(glyph, stroke, transform, width, height);
      })) {
    return expansion;
  }
  if (stroke.dash.has_value()) {
    tiny_skia::PathBuilder source;
    for (const tiny_skia::Path& glyph : glyphs) {
      source.pushPath(glyph);
    }
    const std::optional<tiny_skia::Path> chunk = source.finish();
    tiny_skia::StrokeLimits limits = newLimits();
    std::vector<tiny_skia::Point> directions;
    std::vector<tiny_skia::Point>* const squareCapDirections =
        stroke.lineCap == tiny_skia::LineCap::Square ? &directions : nullptr;
    const std::optional<tiny_skia::Path> dashed =
        chunk.has_value() ? chunk->dash(*stroke.dash, resScale, &limits, squareCapDirections)
                          : std::nullopt;
    if (!dashed.has_value()) {
      expansion.rejected = !charge(limits);
      return expansion;
    }
    tiny_skia::Stroke solid = stroke;
    solid.dash.reset();
    ExpandTinyStrokePiece(*dashed, solid, resScale, limits, charge, expansion, textBudget,
                          limitedStrokes, directions);
    return expansion;
  }
  for (const tiny_skia::Path& glyph : glyphs) {
    tiny_skia::StrokeLimits limits = newLimits();
    if (!ExpandTinyStrokePiece(glyph, stroke, resScale, limits, charge, expansion, textBudget,
                               limitedStrokes)) {
      break;
    }
  }
  return expansion;
}

/**
 * Strokes a text run one chunk at a time, as resvg strokes the part of a span in one chunk: where
 * the strokes of adjacent glyphs overlap, the overlap is covered once. Every dash and stroke runs
 * under the limits \p newLimits returns and is charged through \p charge, which rejects
 * \p drawBudget when it fails. A hairline stroke is drawn by the rasterizer without expansion,
 * its dashes still measured under the limits. Otherwise each chunk's glyph strokes are expanded
 * one by one (see \ref ExpandTinyTextChunkStroke) and filled together; a failed charge rejects
 * \p drawBudget and stops. A dashed run first charges its dash work (see
 * \ref ReserveTinyRunDashWork). A run is not stroked once either budget is rejected.
 */
template <typename NewLimits, typename Charge>
void StrokeTinyTextRun(tiny_skia::MutablePixmapView& pixmap,
                       std::span<const tiny_skia::Path> glyphs, const TextChunkRanges& chunks,
                       const tiny_skia::Paint& paint, const tiny_skia::Stroke& stroke,
                       const tiny_skia::Transform& transform, const tiny_skia::Mask* mask,
                       const NewLimits& newLimits, const Charge& charge,
                       RendererTextMaterializationBudget& textBudget,
                       RendererDrawBudget& drawBudget, std::uint64_t& limitedStrokes) {
  if (textBudget.rejected() || drawBudget.rejected() ||
      !ReserveTinyRunDashWork(stroke.dash, glyphs, drawBudget)) {
    return;
  }
  if (tiny_skia::detail::treatAsHairline(paint, stroke.width, transform).has_value()) {
    for (const tiny_skia::Path& chunk : JoinTinyPathsByChunk(glyphs, chunks)) {
      ++limitedStrokes;
      tiny_skia::StrokeLimits limits = newLimits();
      tiny_skia::Painter::strokePath(pixmap, chunk, paint, stroke, transform, mask, nullptr,
                                     &limits);
      if (!charge(limits)) {
        return;
      }
    }
    return;
  }
  const float resScale = tiny_skia::PathStroker::computeResolutionScale(transform);
  const auto width = static_cast<float>(pixmap.width());
  const auto height = static_cast<float>(pixmap.height());
  for (const auto& [begin, end] : chunks.ranges(glyphs.size())) {
    const TinyTextChunkExpansion expansion =
        ExpandTinyTextChunkStroke(glyphs.subspan(begin, end - begin), stroke, transform, resScale,
                                  width, height, newLimits, charge, textBudget, limitedStrokes);
    if (expansion.rejected) {
      drawBudget.reject();
      return;
    }
    if (const std::optional<tiny_skia::Path> joined = expansion.join()) {
      tiny_skia::Painter::fillStrokeOutline(pixmap, *joined, paint, transform, mask);
    }
  }
}

/// \p paint, or nothing if it cannot leave a mark, see \ref CanLeaveMark. Text that is drawn with
/// it then loses nothing.
std::optional<tiny_skia::Paint> PaintIfVisible(std::optional<tiny_skia::Paint> paint,
                                               bool canLeaveMark) {
  return canLeaveMark ? std::move(paint) : std::nullopt;
}

/// The text's fill re-applied to a span that has no resolved fill of its own, with the span's
/// \p spanOpacity. A solid text fill is resolved from its color with the product of the text's
/// `fill-opacity` and \p spanOpacity, quantized once; any other keeps \p resolvedTextFill, the
/// text's already resolved fill color, and applies \p spanOpacity on top of it.
css::RGBA ReappliedTextFill(const PaintParams& textPaint, const css::Color& resolvedTextFill,
                            double spanOpacity) {
  if (const auto* solid = std::get_if<PaintServer::Solid>(&textPaint.fill)) {
    return solid->color.resolve(textPaint.currentColor,
                                NarrowToFloat(textPaint.fillOpacity * spanOpacity));
  }
  return resolvedTextFill.resolve(textPaint.currentColor, NarrowToFloat(spanOpacity));
}

#endif

tiny_skia::Color toTinyColor(const css::RGBA& rgba) {
  return tiny_skia::Color::fromRgba8(rgba.r, rgba.g, rgba.b, rgba.a);
}

tiny_skia::Point toTinyPoint(const Vector2d& value) {
  return tiny_skia::Point::fromXY(NarrowToFloat(value.x), NarrowToFloat(value.y));
}

std::optional<tiny_skia::Rect> toTinyRect(const Box2d& box) {
  return tiny_skia::Rect::fromLTRB(NarrowToFloat(box.topLeft.x), NarrowToFloat(box.topLeft.y),
                                   NarrowToFloat(box.bottomRight.x),
                                   NarrowToFloat(box.bottomRight.y));
}

/// Whether \p box, drawn with \p deviceFromBox and \p outset past its edges, can cover part of a
/// surface of \p size pixels, see \ref CanReachSurface.
bool CoversSurface(const Box2d& box, double outset, const Transform2d& deviceFromBox,
                   const tiny_skia::IntSize& size) {
  if (box.topLeft.x > box.bottomRight.x || box.topLeft.y > box.bottomRight.y) {
    return false;
  }
  return CanReachSurface(box.inflatedBy(outset), deviceFromBox,
                         Vector2d(size.width(), size.height()));
}

/// Converts \p box to draw it on a surface of \p size pixels. A box that covers part of the surface
/// but does not fit in floats is counted in \p polygonBudget as a lost path.
///
/// @param outset Distance that the drawing goes past the edges of the box, in units of the box.
std::optional<tiny_skia::Rect> ToDrawnRect(const Box2d& box, double outset,
                                           const Transform2d& deviceFromBox,
                                           const tiny_skia::IntSize& size,
                                           tiny_skia::LinearPathBudget* polygonBudget) {
  const std::optional<tiny_skia::Rect> rect = toTinyRect(box);
  if (!rect.has_value() && polygonBudget != nullptr &&
      CoversSurface(box, outset, deviceFromBox, size)) {
    polygonBudget->recordLostPath();
  }
  return rect;
}

tiny_skia::FillRule toTinyFillRule(FillRule fillRule) {
  switch (fillRule) {
    case FillRule::NonZero: return tiny_skia::FillRule::Winding;
    case FillRule::EvenOdd: return tiny_skia::FillRule::EvenOdd;
  }

  UTILS_UNREACHABLE();
}

tiny_skia::LineCap toTinyLineCap(StrokeLinecap lineCap) {
  switch (lineCap) {
    case StrokeLinecap::Butt: return tiny_skia::LineCap::Butt;
    case StrokeLinecap::Round: return tiny_skia::LineCap::Round;
    case StrokeLinecap::Square: return tiny_skia::LineCap::Square;
  }

  UTILS_UNREACHABLE();
}

tiny_skia::LineJoin toTinyLineJoin(StrokeLinejoin lineJoin) {
  switch (lineJoin) {
    case StrokeLinejoin::Miter: return tiny_skia::LineJoin::Miter;
    case StrokeLinejoin::Round: return tiny_skia::LineJoin::Round;
    case StrokeLinejoin::Bevel: return tiny_skia::LineJoin::Bevel;
  }

  UTILS_UNREACHABLE();
}

tiny_skia::SpreadMode toTinySpreadMode(GradientSpreadMethod spreadMethod) {
  switch (spreadMethod) {
    case GradientSpreadMethod::Pad: return tiny_skia::SpreadMode::Pad;
    case GradientSpreadMethod::Reflect: return tiny_skia::SpreadMode::Reflect;
    case GradientSpreadMethod::Repeat: return tiny_skia::SpreadMode::Repeat;
  }

  UTILS_UNREACHABLE();
}

enum class TinyPathCloseBehavior : uint8_t {
  Preserve,
  EndWithLine,
};

enum class TinyPathContourClosure : uint8_t { Authored, Implicit };

std::optional<std::size_t> TinyPathVerbCapacity(const Path& spline,
                                                TinyPathContourClosure contourClosure) {
  const std::size_t commands = spline.commands().size();
  if (contourClosure == TinyPathContourClosure::Authored) {
    return commands;
  }
  // Each implicit close has a MoveTo point; clip copies admit C+P work and backing storage.
  static_assert(sizeof(tiny_skia::PathVerb) <= sizeof(Path::Command));
  static_assert(sizeof(tiny_skia::Point) + sizeof(tiny_skia::PathVerb) <= sizeof(Vector2d));
  if (spline.points().size() > std::numeric_limits<std::size_t>::max() - commands) {
    return std::nullopt;
  }
  return commands + spline.points().size();
}

void CloseImplicitContour(tiny_skia::PathBuilder& builder, TinyPathContourClosure contourClosure,
                          bool hasOpenContour) {
  if (contourClosure == TinyPathContourClosure::Implicit && hasOpenContour) {
    builder.close();
  }
}

tiny_skia::Path toTinyPath(
    const Path& spline, TinyPathCloseBehavior closeBehavior = TinyPathCloseBehavior::Preserve,
    TinyPathContourClosure contourClosure = TinyPathContourClosure::Authored) {
  const auto verbsCapacity = TinyPathVerbCapacity(spline, contourClosure);
  if (!verbsCapacity) {
    return {};
  }
  const auto points = spline.points();
  tiny_skia::PathBuilder builder(*verbsCapacity, points.size());
  bool hasOpenContour = false;

  for (const Path::Command& command : spline.commands()) {
    switch (command.verb) {
      case Path::Verb::MoveTo: {
        CloseImplicitContour(builder, contourClosure, hasOpenContour);
        const Vector2d& point = points[command.pointIndex];
        builder.moveTo(NarrowToFloat(point.x), NarrowToFloat(point.y));
        hasOpenContour = true;
        break;
      }
      case Path::Verb::LineTo: {
        const Vector2d& point = points[command.pointIndex];
        builder.lineTo(NarrowToFloat(point.x), NarrowToFloat(point.y));
        break;
      }
      case Path::Verb::QuadTo: {
        const Vector2d& control = points[command.pointIndex];
        const Vector2d& endPoint = points[command.pointIndex + 1];
        builder.quadTo(NarrowToFloat(control.x), NarrowToFloat(control.y),
                       NarrowToFloat(endPoint.x), NarrowToFloat(endPoint.y));
        break;
      }
      case Path::Verb::CurveTo: {
        const Vector2d& control1 = points[command.pointIndex];
        const Vector2d& control2 = points[command.pointIndex + 1];
        const Vector2d& endPoint = points[command.pointIndex + 2];
        builder.cubicTo(NarrowToFloat(control1.x), NarrowToFloat(control1.y),
                        NarrowToFloat(control2.x), NarrowToFloat(control2.y),
                        NarrowToFloat(endPoint.x), NarrowToFloat(endPoint.y));
        break;
      }
      case Path::Verb::ClosePath: {
        if (closeBehavior == TinyPathCloseBehavior::Preserve) {
          builder.close();
        } else {
          const Vector2d& subpathStart = points[command.pointIndex];
          builder.lineTo(NarrowToFloat(subpathStart.x), NarrowToFloat(subpathStart.y));
        }
        hasOpenContour = false;
        break;
      }
    }
  }
  CloseImplicitContour(builder, contourClosure, hasOpenContour);

  return builder.finish().value_or(tiny_skia::Path());
}

/// Marks a registry whose conversion-cache invalidation listeners are already connected.
///
/// The sentinel lives in the registry's context store, so it dies with the registry: a later
/// registry allocated at the same address correctly misses it and gets its own listeners.
/// Pointer identity on the registry alone could not tell those two cases apart.
struct CacheListenersInstalled {};

void OnComputedPathChanged(Registry& registry, Entity entity) {
  // entt allows `remove` on a component the entity does not hold; it is a cheap no-op there.
  registry.remove<components::TinySkiaPathCacheComponent>(entity);
}

void OnLoadedImageChanged(Registry& registry, Entity entity) {
  registry.remove<components::TinySkiaImageCacheComponent>(entity);
}

/// Connects the listeners that drop a cached conversion when its source changes or goes away.
/// Idempotent, and called before any cache entry is installed on \p registry.
///
/// Wiring on that first installation rather than at frame entry is sufficient, even though a
/// backend that wires later than the render tree's rebuild would normally risk a stale entry:
/// no cache entry on \p registry can predate the connection, because the same call path that
/// creates the first one connects the listeners first. Every source mutation that could
/// invalidate an entry therefore happens after the listeners are attached, including the ones
/// a later frame's render-tree rebuild fires. A signal missed before the first entry exists has
/// nothing to invalidate.
///
/// \p checkedThisFrame memoizes the last registry the caller verified, so the context-store
/// lookup runs once per frame per document instead of once per draw. The memo is reset at every
/// frame boundary, which is what makes it safe: a registry cannot be destroyed and a new one
/// allocated at the same address in the middle of a frame while the caller holds entity handles
/// into it, so unlike a persistent pointer cache the memo cannot confuse two registries. The
/// context-store sentinel remains the authority across frames.
void EnsureCacheInvalidationWired(Registry& registry, const Registry*& checkedThisFrame) {
  if (checkedThisFrame == &registry) {
    return;
  }

  checkedThisFrame = &registry;
  if (registry.ctx().contains<CacheListenersInstalled>()) {
    return;
  }

  registry.ctx().emplace<CacheListenersInstalled>();
  // Materialize both cache pools here, while the registry is quiescent. The listeners below
  // remove those components, and a removal on an entity that never held one still has to reach
  // the pool, which would otherwise be created for the first time from inside a destruction
  // signal. Creating it up front removes the need to reason about that at all.
  static_cast<void>(registry.storage<components::TinySkiaPathCacheComponent>());
  static_cast<void>(registry.storage<components::TinySkiaImageCacheComponent>());
  registry.on_update<components::ComputedPathComponent>().connect<&OnComputedPathChanged>();
  registry.on_destroy<components::ComputedPathComponent>().connect<&OnComputedPathChanged>();
  registry.on_update<components::LoadedImageComponent>().connect<&OnLoadedImageChanged>();
  registry.on_destroy<components::LoadedImageComponent>().connect<&OnLoadedImageChanged>();
  // A `foreignObject` frame is drawn as an image from its element too; binding another frame
  // replaces the component, and clearing it destroys the component.
  registry.on_update<components::RenderTargetComponent>().connect<&OnLoadedImageChanged>();
  registry.on_destroy<components::RenderTargetComponent>().connect<&OnLoadedImageChanged>();
  // Leaving the connections attached across renderer destruction is intentional: these are
  // free functions with no captured state, so they are safe to outlive any renderer, and the
  // connections die with the registry.
}

/// Selects the cache slot that holds \p closeBehavior's conversion.
///
/// Written as an exhaustive switch, like the other `toTiny*` mappings in this file, rather than
/// as a two-way ternary. A ternary silently folds any future close behavior into the `openedPath`
/// slot, which would serve one behavior's outline for another - a wrong-pixels bug that no test
/// of the existing two behaviors can see. Here `-Wswitch` names the missing case instead.
std::optional<tiny_skia::Path>& cacheSlotFor(components::TinySkiaPathCacheComponent& cache,
                                             TinyPathCloseBehavior closeBehavior,
                                             const std::optional<Transform2d>& hostFromLocal) {
  if (hostFromLocal.has_value()) {
    // The host-space geometry is a function of the CTM as well as the spline, and only the spline
    // is covered by the `ComputedPathComponent` invalidation above. Drop both host slots when the
    // producing transform changes.
    if (!cache.hostFromLocal.has_value() || *cache.hostFromLocal != *hostFromLocal) {
      cache.hostFromLocal = *hostFromLocal;
      cache.hostSpaceClosedPath.reset();
      cache.hostSpaceOpenedPath.reset();
    }

    switch (closeBehavior) {
      case TinyPathCloseBehavior::Preserve: return cache.hostSpaceClosedPath;
      case TinyPathCloseBehavior::EndWithLine: return cache.hostSpaceOpenedPath;
    }

    UTILS_UNREACHABLE();
  }

  switch (closeBehavior) {
    case TinyPathCloseBehavior::Preserve: return cache.closedPath;
    case TinyPathCloseBehavior::EndWithLine: return cache.openedPath;
  }

  UTILS_UNREACHABLE();
}

/// Returns `shape.path` in tiny-skia form, converting it on a cache miss.
///
/// When the shape carries a source entity the conversion is memoized on that entity and the
/// returned reference points into the cache component, which stays valid until the entity's
/// geometry changes. Without a source entity (overlay drawing, test harnesses) the conversion
/// lands in \p scratch, which the caller must keep alive for as long as it uses the result.
const tiny_skia::Path& ResolveTinyPath(const PathShape& shape, TinyPathCloseBehavior closeBehavior,
                                       tiny_skia::Path& scratch, const Registry*& checkedThisFrame,
                                       RendererTinySkiaFrameCounters& counters) {
  EntityHandle source = shape.sourceEntity;
  if (!source) {
    ++counters.pathConversions;
    scratch = toTinyPath(shape.pathOrEmpty(), closeBehavior);
    return scratch;
  }

  EnsureCacheInvalidationWired(*source.registry(), checkedThisFrame);
  auto& cache = source.get_or_emplace<components::TinySkiaPathCacheComponent>();
  std::optional<tiny_skia::Path>& slot = cacheSlotFor(cache, closeBehavior, shape.hostFromLocal);
  if (!slot.has_value()) {
    ++counters.pathConversions;
    slot = toTinyPath(shape.pathOrEmpty(), closeBehavior);
  }
  return *slot;
}

#ifdef DONNER_TEXT_ENABLED
/**
 * A text run's glyph paths for its fill and stroke passes. When the stroke's dash has only
 * zero-length gaps, each glyph's stroke path ends its contours with explicit closing lines instead
 * of ClosePath, as a dashed path stroke's does, so the dash stroker caps each contour start. When
 * the stroke is solid in place of dashes, its paths have no contours that lie in a gap.
 */
class TinyRunGlyphPaths {
public:
  /// @param openDashSeam Whether the run's stroke dash has only zero-length gaps.
  explicit TinyRunGlyphPaths(bool openDashSeam) : openDashSeam_(openDashSeam) {}

  /// Sets whether the run's stroke dash has only zero-length gaps; call before \ref add.
  void setOpenDashSeam(bool openDashSeam) { openDashSeam_ = openDashSeam; }

  /// Sets \ref StrokeStyle::gapAtStart of the run's stroke; call before \ref add.
  void setGapAtStart(const std::optional<double>& gapAtStart) { gapAtStart_ = gapAtStart; }

  /// Adds a placed glyph outline.
  void add(const Path& glyph) {
    fill_.push_back(toTinyPath(glyph));
    if (openDashSeam_) {
      stroke_.push_back(toTinyPath(glyph, TinyPathCloseBehavior::EndWithLine));
    } else if (gapAtStart_.has_value()) {
      stroke_.push_back(toTinyPath(glyph.withoutSubpathsUpTo(*gapAtStart_)));
    }
  }

  /// Number of glyph paths added.
  [[nodiscard]] std::size_t size() const { return fill_.size(); }
  /// Paths for the fill pass, borrowed from this object until the next \ref add.
  [[nodiscard]] std::span<const tiny_skia::Path> fill() const UTILS_LIFETIME_BOUND { return fill_; }
  /// Paths for the stroke pass, borrowed from this object until the next \ref add.
  [[nodiscard]] std::span<const tiny_skia::Path> stroke() const UTILS_LIFETIME_BOUND {
    return openDashSeam_ || gapAtStart_.has_value() ? std::span<const tiny_skia::Path>(stroke_)
                                                    : fill();
  }

private:
  bool openDashSeam_;
  std::optional<double> gapAtStart_;
  std::vector<tiny_skia::Path> fill_;
  std::vector<tiny_skia::Path> stroke_;
};
#endif

/// Returns \p image's pixels premultiplied, converting them on a cache miss.
///
/// Mirrors \ref ResolveTinyPath: the payload is memoized on \p source when there is one, and
/// otherwise converted into \p scratch, which the caller must keep alive for as long as it uses
/// the result. A cached payload whose dimensions no longer match \p image is reconverted rather
/// than sampled at the wrong extent.
std::span<const std::uint8_t> ResolvePremultipliedImage(const ImageResource& image,
                                                        EntityHandle source,
                                                        std::vector<std::uint8_t>& scratch,
                                                        const Registry*& checkedThisFrame,
                                                        RendererTinySkiaFrameCounters& counters) {
  if (!source) {
    ++counters.imagePremultiplies;
    PremultiplyRgbaInto(image.data, scratch);
    return scratch;
  }

  EnsureCacheInvalidationWired(*source.registry(), checkedThisFrame);
  auto& cache = source.get_or_emplace<components::TinySkiaImageCacheComponent>();
  if (cache.premultiplied.size() != image.data.size() || cache.width != image.width ||
      cache.height != image.height) {
    ++counters.imagePremultiplies;
    PremultiplyRgbaInto(image.data, cache.premultiplied);
    cache.width = image.width;
    cache.height = image.height;
  }
  return cache.premultiplied;
}

ImageRendering ResolveImageRendering(const ImageParams& params) {
  if (params.imageRendering == ImageRendering::Auto && params.imageRenderingPixelated) {
    return ImageRendering::Pixelated;
  }

  return params.imageRendering;
}

tiny_skia::FilterQuality FilterQualityForImageRendering(ImageRendering imageRendering) {
  switch (ImageSamplingKernelFor(imageRendering)) {
    case ImageSamplingKernel::Nearest: return tiny_skia::FilterQuality::Nearest;
    case ImageSamplingKernel::MitchellCubic: return tiny_skia::FilterQuality::Bicubic;
    case ImageSamplingKernel::Bilinear:
    case ImageSamplingKernel::PixelatedSmooth: return tiny_skia::FilterQuality::Bilinear;
  }

  return tiny_skia::FilterQuality::Bilinear;
}

Transform2d MakeDestFromSourceTransform(const Box2d& targetRect, int sourceWidth, int sourceHeight,
                                        const Transform2d& destFromLocal) {
  return Transform2d::Scale(targetRect.width() / static_cast<double>(sourceWidth),
                            targetRect.height() / static_cast<double>(sourceHeight)) *
         Transform2d::Translate(targetRect.topLeft) * destFromLocal;
}

struct PixelatedAxisScale {
  double roundedScale = 0.0;
  std::int64_t integerScale = 1;
  bool finite = false;
};

PixelatedAxisScale ResolvePixelatedAxisScale(const Vector2d& transformedUnitAxis) {
  PixelatedAxisScale result;
  result.roundedScale = std::floor(transformedUnitAxis.length() + 0.5);
  result.finite = std::isfinite(result.roundedScale);
  if (result.finite) {
    result.integerScale =
        std::max<std::int64_t>(1, static_cast<std::int64_t>(std::min<double>(
                                      result.roundedScale, kMaxImageSamplingDimension)));
  }
  return result;
}

struct PixelatedSamplingPlan {
  Transform2d destFromSource;
  std::int64_t integerScaleX = 1;
  std::int64_t integerScaleY = 1;
  std::int64_t intermediateWidth = 0;
  std::int64_t intermediateHeight = 0;
  bool needsIntermediate = false;
  bool canMaterializeIntermediate = false;
};

PixelatedSamplingPlan MakePixelatedSamplingPlan(const Box2d& targetRect, int sourceWidth,
                                                int sourceHeight,
                                                const Transform2d& destFromLocal) {
  PixelatedSamplingPlan result;
  result.destFromSource =
      MakeDestFromSourceTransform(targetRect, sourceWidth, sourceHeight, destFromLocal);

  const PixelatedAxisScale scaleX =
      ResolvePixelatedAxisScale(result.destFromSource.transformVector(Vector2d(1.0, 0.0)));
  const PixelatedAxisScale scaleY =
      ResolvePixelatedAxisScale(result.destFromSource.transformVector(Vector2d(0.0, 1.0)));
  const bool finiteScale = scaleX.finite && scaleY.finite;
  result.integerScaleX = finiteScale ? scaleX.integerScale : 1;
  result.integerScaleY = finiteScale ? scaleY.integerScale : 1;
  result.intermediateWidth = static_cast<std::int64_t>(sourceWidth) * result.integerScaleX;
  result.intermediateHeight = static_cast<std::int64_t>(sourceHeight) * result.integerScaleY;
  result.needsIntermediate = result.integerScaleX > 1 || result.integerScaleY > 1;
  result.canMaterializeIntermediate =
      finiteScale && scaleX.roundedScale <= kMaxImageSamplingDimension &&
      scaleY.roundedScale <= kMaxImageSamplingDimension &&
      result.intermediateWidth <= kMaxImageSamplingDimension &&
      result.intermediateHeight <= kMaxImageSamplingDimension &&
      static_cast<std::size_t>(result.intermediateWidth * result.intermediateHeight) <=
          kMaxImageSamplingSurfacePixels;
  return result;
}

std::optional<tiny_skia::Pixmap> CreatePixelatedIntermediate(const tiny_skia::PixmapView& source,
                                                             const PixelatedSamplingPlan& plan) {
  if (!plan.needsIntermediate || !plan.canMaterializeIntermediate) {
    return std::nullopt;
  }

  std::optional<tiny_skia::Pixmap> intermediate =
      tiny_skia::Pixmap::fromSize(static_cast<std::uint32_t>(plan.intermediateWidth),
                                  static_cast<std::uint32_t>(plan.intermediateHeight));
  if (!intermediate.has_value()) {
    return std::nullopt;
  }

  tiny_skia::PixmapPaint nearest;
  nearest.quality = tiny_skia::FilterQuality::Nearest;
  nearest.blendMode = tiny_skia::BlendMode::Source;
  tiny_skia::MutablePixmapView intermediateView = intermediate->mutableView();
  tiny_skia::Painter::drawPixmap(
      intermediateView, 0, 0, source, nearest,
      toTinyTransform(Transform2d::Scale(static_cast<double>(plan.integerScaleX),
                                         static_cast<double>(plan.integerScaleY))));
  return intermediate;
}

void DrawProceduralPixelatedImage(const tiny_skia::PixmapView& source, int sourceWidth,
                                  int sourceHeight, const Transform2d& destFromSource,
                                  tiny_skia::Pixmap& destination, tiny_skia::PixmapPaint paint,
                                  const tiny_skia::Mask* mask, bool verbose) {
  std::vector<std::uint8_t> proceduralPixels = RasterizeImagePremultiplied(
      source.data(), sourceWidth, sourceHeight, destFromSource,
      static_cast<int>(destination.width()), static_cast<int>(destination.height()),
      ImageSamplingKernel::PixelatedSmooth);
  std::optional<tiny_skia::Pixmap> procedural = tiny_skia::Pixmap::fromVec(
      std::move(proceduralPixels), tiny_skia::IntSize(destination.width(), destination.height()));
  if (!procedural.has_value()) {
    if (verbose) {
      std::cerr << "RendererTinySkia: pixelated image exceeds the raster surface budget\n";
    }
    return;
  }

  tiny_skia::MutablePixmapView destinationView = destination.mutableView();
  tiny_skia::Painter::drawPixmap(destinationView, 0, 0, procedural->view(), paint,
                                 toTinyTransform(Transform2d()), mask);
}

// `transformPath` now lives in the shared (text-gated) PlacedTextGeometry header
// so both backends share one definition.

inline Lengthd toPercent(Lengthd value, bool numbersArePercent) {
  if (!numbersArePercent) {
    return value;
  }

  if (value.unit == Lengthd::Unit::None) {
    value.value *= 100.0;
    value.unit = Lengthd::Unit::Percent;
  }

  return value;
}

inline double resolveGradientCoord(Lengthd value, const Box2d& viewBox, bool numbersArePercent,
                                   const FontMetrics& fontMetrics) {
  return toPercent(value, numbersArePercent).toPixels(viewBox, fontMetrics);
}

Vector2d resolveGradientCoords(Lengthd x, Lengthd y, const Box2d& viewBox, bool numbersArePercent,
                               const FontMetrics& fontMetrics) {
  return Vector2d(
      toPercent(x, numbersArePercent).toPixels(viewBox, fontMetrics, Lengthd::Extent::X),
      toPercent(y, numbersArePercent).toPixels(viewBox, fontMetrics, Lengthd::Extent::Y));
}

/// Whether a radial gradient's start and end circles count as identical, the one case in which a
/// canvas two-point gradient (which SVG 2 `fr` follows) paints nothing, using the tolerances of the
/// tiny-skia radial gradient this renderer draws with.
/// For concentric circles (centers within 2^-15), tiny-skia treats radii within 2^-15 of each other
/// as identical circles; otherwise it draws a start radius of at most 2^-15 as an ordinary radial
/// gradient, and paints nothing when the radii are within 2^-12 of each other (its rejection of two
/// radii both at most 2^-12 falls inside that case).
/// Keep this identical in meaning to the Geode renderer's copy so both backends drop the same
/// draws.
bool radialCirclesCoincide(const Vector2d& center, double radius, const Vector2d& focalCenter,
                           double focalRadius) {
  constexpr double kDegenerateTolerance = 1.0 / (1 << 15);
  constexpr double kConcentricRadiusTolerance = 1.0 / (1 << 12);
  if (!NearZero((center - focalCenter).length(), kDegenerateTolerance)) {
    return false;
  }
  return NearEquals(radius, focalRadius, kDegenerateTolerance) ||
         (focalRadius > kDegenerateTolerance &&
          NearEquals(radius, focalRadius, kConcentricRadiusTolerance));
}

/// Resolves the `gradientTransform` of a gradient, or the identity if it has none.
/// @return The transform, all zero if it is singular, or nullopt if it is not finite.
std::optional<Transform2d> resolveGradientTransform(
    const components::ComputedLocalTransformComponent* maybeTransformComponent,
    const Box2d& viewBox, const FontMetrics& fontMetrics) {
  if (maybeTransformComponent == nullptr) {
    return Transform2d();
  }

  const Vector2d origin = maybeTransformComponent->transformOrigin;
  const std::optional<Transform2d> maybeParentFromEntity =
      maybeTransformComponent->rawCssTransform.tryCompute(viewBox, fontMetrics);
  if (!maybeParentFromEntity.has_value()) {
    return std::nullopt;
  }
  // INVARIANT: Translate by `-origin` first, as LayoutSystem::getEntityFromParentTransform does for
  // shapes. The other order moves the center of a scaled gradient off the shape (#621).
  const Transform2d pivotedParentFromEntity =
      Transform2d::Translate(-origin) * *maybeParentFromEntity * Transform2d::Translate(origin);
  if (!std::all_of(std::begin(pivotedParentFromEntity.data), std::end(pivotedParentFromEntity.data),
                   [](double value) { return std::isfinite(value); })) {
    return std::nullopt;
  }
  // INVARIANT: Test the gradient's own transform. A transform after it can magnify the rounding
  // error, and the product would then not count as singular.
  return IsSingular(pivotedParentFromEntity) ? Transform2d::Scale(0.0) : pivotedParentFromEntity;
}

/// Whether \p bounds has no size on an axis, so that objectBoundingBox units do not exist in it.
bool HasNoObjectBoundingBox(const Box2d& bounds) {
  constexpr double kDegenerateBBoxTolerance = 1e-6;
  return NearZero(bounds.width(), kDegenerateBBoxTolerance) ||
         NearZero(bounds.height(), kDegenerateBBoxTolerance);
}

/// Resolves the transform from gradient units to the path.
/// @return The transform, or nullopt if it is not finite.
std::optional<Transform2d> resolveGradientPathTransform(
    EntityHandle handle, const components::PaintResolvedReference& ref, bool objectBoundingBox,
    const Box2d& referenceBounds, const Box2d& viewBox, const FontMetrics& fontMetrics) {
  Transform2d pathFromGradientUnits;
  if (objectBoundingBox) {
    const std::optional<Transform2d> maybeUnitBoxFromGradientUnits =
        resolveGradientTransform(handle.try_get<components::ComputedLocalTransformComponent>(),
                                 kUnitPathBounds, fontMetrics);
    if (!maybeUnitBoxFromGradientUnits.has_value()) {
      return std::nullopt;
    }
    const Transform2d objectBoundingBoxFromUnitBox =
        Transform2d::Scale(referenceBounds.size()) *
        Transform2d::Translate(referenceBounds.topLeft);
    pathFromGradientUnits = *maybeUnitBoxFromGradientUnits * objectBoundingBoxFromUnitBox;
  } else {
    const std::optional<Transform2d> maybeContextFromGradientUnits = resolveGradientTransform(
        handle.try_get<components::ComputedLocalTransformComponent>(), viewBox, fontMetrics);
    if (!maybeContextFromGradientUnits.has_value()) {
      return std::nullopt;
    }
    pathFromGradientUnits = *maybeContextFromGradientUnits;
  }

  if (ref.contextRemap) {
    pathFromGradientUnits = pathFromGradientUnits * ref.contextRemap->entityFromContextTransform;
  }
  if (!std::all_of(std::begin(pathFromGradientUnits.data), std::end(pathFromGradientUnits.data),
                   [](double value) { return std::isfinite(value); })) {
    return std::nullopt;
  }

  return pathFromGradientUnits;
}

/// Wraps a gradient, or the single color it degenerates to, as a shader that interpolates in
/// \p colorInterpolation.
template <typename GradientT>
tiny_skia::Shader finishGradientShader(std::variant<tiny_skia::Color, GradientT>&& shader,
                                       ColorInterpolation colorInterpolation) {
  if (auto* gradient = std::get_if<GradientT>(&shader)) {
    gradient->base_.setLinearLight(colorInterpolation == ColorInterpolation::LinearRGB);
    return tiny_skia::Shader(std::move(*gradient));
  }
  return tiny_skia::Shader(std::get<tiny_skia::Color>(shader));
}

/// @param[out] lost Set if the gradient cannot be evaluated in floats. One stop is a solid fill, so
///   it can be.
std::optional<tiny_skia::Shader> instantiateLinearGradientShader(
    const components::ComputedLinearGradientComponent& linear,
    const components::ComputedGradientComponent& computedGradient, const Box2d& bounds,
    bool numbersArePercent, std::vector<tiny_skia::GradientStop> stops,
    const tiny_skia::Transform& shaderTransform, bool& lost) {
  if (stops.size() == 1) {
    return tiny_skia::Shader(stops.front().color);
  }
  const Vector2d start = resolveGradientCoords(linear.x1, linear.y1, bounds, numbersArePercent,
                                               computedGradient.fontMetrics);
  const Vector2d end = resolveGradientCoords(linear.x2, linear.y2, bounds, numbersArePercent,
                                             computedGradient.fontMetrics);
  const tiny_skia::Point tinyStart = toTinyPoint(start);
  const tiny_skia::Point tinyEnd = toTinyPoint(end);
  const float length = (tinyEnd - tinyStart).length();
  if (!std::isfinite(length)) {
    lost = true;
    return std::nullopt;
  }
  if (length <= tiny_skia::kDegenerateThreshold) {
    // SPEC: SVG 2, section 14.2.2.2 (Notes on linear gradients): coinciding start and end points
    // fill with the last stop's color and opacity for every spreadMethod. tiny-skia returns an
    // average color for reflect and repeat.
    return tiny_skia::Shader(stops.back().color);
  }
  auto shader = tiny_skia::LinearGradient::create(tinyStart, tinyEnd, std::move(stops),
                                                  toTinySpreadMode(computedGradient.spreadMethod),
                                                  shaderTransform);
  if (!shader.has_value()) {
    lost = true;
    return std::nullopt;
  }

  return finishGradientShader(std::move(*shader), computedGradient.colorInterpolation);
}

/// @param[out] lost Set if the gradient cannot be evaluated in floats. A radius past them still
///   gives a shader, which does not have the right colors. One stop is a solid fill, so it can be
///   evaluated.
std::optional<tiny_skia::Shader> instantiateRadialGradientShader(
    const components::ComputedRadialGradientComponent& radial,
    const components::ComputedGradientComponent& computedGradient, const Box2d& bounds,
    bool numbersArePercent, std::vector<tiny_skia::GradientStop> stops,
    const tiny_skia::Transform& shaderTransform, bool& lost) {
  const double radius =
      resolveGradientCoord(radial.r, bounds, numbersArePercent, computedGradient.fontMetrics);
  const Vector2d center = resolveGradientCoords(radial.cx, radial.cy, bounds, numbersArePercent,
                                                computedGradient.fontMetrics);
  const double focalRadius =
      resolveGradientCoord(radial.fr, bounds, numbersArePercent, computedGradient.fontMetrics);
  const Vector2d focalCenter =
      resolveGradientCoords(radial.fx.value_or(radial.cx), radial.fy.value_or(radial.cy), bounds,
                            numbersArePercent, computedGradient.fontMetrics);

  if (NearZero(radius)) {
    return tiny_skia::Shader(stops.back().color);
  }

  // SPEC: SVG 2, section 14.2.3.2 (Notes on radial gradients): a start circle that fully overlaps
  // with the end circle draws nothing. Only identical circles do that. One that contains the end
  // circle still paints the whole plane. The text does not say if that also holds for one stop,
  // which section 14.2.4.3 paints as a solid fill. Here it does, so the number of stops does not
  // matter.
  if (radialCirclesCoincide(center, radius, focalCenter, focalRadius)) {
    return std::nullopt;
  }
  if (stops.size() == 1) {
    return tiny_skia::Shader(stops.front().color);
  }

  auto shader = tiny_skia::RadialGradient::create(
      toTinyPoint(focalCenter), NarrowToFloat(focalRadius), toTinyPoint(center),
      NarrowToFloat(radius), std::move(stops), toTinySpreadMode(computedGradient.spreadMethod),
      shaderTransform);
  lost = !shader.has_value() || !std::isfinite(NarrowToFloat(radius)) ||
         !std::isfinite(NarrowToFloat(focalRadius));
  if (!shader.has_value()) {
    return std::nullopt;
  }

  return finishGradientShader(std::move(*shader), computedGradient.colorInterpolation);
}

/// Whether \p gradient has nothing to paint for a shape with \p referenceBounds: it has no stops, a
/// negative radius, or objectBoundingBox units without a bounding box.
bool GradientPaintsNothing(EntityHandle handle,
                           const components::ComputedGradientComponent& gradient,
                           const Box2d& referenceBounds) {
  if (gradient.stops.empty() || (gradient.gradientUnits == GradientUnits::ObjectBoundingBox &&
                                 HasNoObjectBoundingBox(referenceBounds))) {
    return true;
  }
  // INVARIANT: Check the radii here, or a gradient with an invalid radius would paint a solid color
  // if it has one stop or a radius near zero. Every length unit keeps the sign.
  const auto* radial = handle.try_get<components::ComputedRadialGradientComponent>();
  return radial != nullptr && (radial->r.value < 0.0 || radial->fr.value < 0.0);
}

/// Makes the shader of the linear or radial gradient \p handle from its converted \p stops. A
/// singular transform gives none.
///
/// @param userSpaceViewBox View box that the lengths of a `userSpaceOnUse` gradient refer to.
/// @param[out] lost Set if the shader cannot be made although \p pathFromGradientUnits is not
///   singular. The caller clears it.
std::optional<tiny_skia::Shader> MakeLinearOrRadialShader(
    EntityHandle handle, const components::ComputedGradientComponent& gradient,
    const Box2d& userSpaceViewBox, const Transform2d& pathFromGradientUnits,
    std::vector<tiny_skia::GradientStop> stops, bool& lost) {
  if (IsSingular(pathFromGradientUnits)) {
    return std::nullopt;
  }
  const bool objectBoundingBox = gradient.gradientUnits == GradientUnits::ObjectBoundingBox;
  const Box2d& bounds = objectBoundingBox ? kUnitPathBounds : userSpaceViewBox;
  const tiny_skia::Transform shaderTransform = toTinyTransform(pathFromGradientUnits);

  std::optional<tiny_skia::Shader> shader;
  if (const auto* linear = handle.try_get<components::ComputedLinearGradientComponent>()) {
    shader = instantiateLinearGradientShader(*linear, gradient, bounds, objectBoundingBox,
                                             std::move(stops), shaderTransform, lost);
  } else if (const auto* radial = handle.try_get<components::ComputedRadialGradientComponent>()) {
    shader = instantiateRadialGradientShader(*radial, gradient, bounds, objectBoundingBox,
                                             std::move(stops), shaderTransform, lost);
  }
  return shader;
}

/// Makes the shader of the gradient that \p ref names.
///
/// @param[out] lost Set if the gradient has something to paint, but its numbers cannot be used, or
///   if a limit refused its document. A singular transform or two equal circles paint nothing. A
///   budget counts what it refuses itself.
/// @return The shader, or nullopt for a paint server that is not a gradient or paints nothing here.
std::optional<tiny_skia::Shader> instantiateGradientShader(
    RendererDrawBudget& drawBudget, const components::PaintResolvedReference& ref,
    const Box2d& pathBounds, const Box2d& viewBox, const css::RGBA& currentColor, float opacity,
    bool& lost) {
  lost = false;
  const EntityHandle handle = ref.reference.handle;
  const auto* computedGradient =
      handle ? handle.try_get<components::ComputedGradientComponent>() : nullptr;
  if (computedGradient == nullptr || !computedGradient->initialized) {
    return std::nullopt;
  }
  if (computedGradient->contentRefused) {
    lost = true;
    return std::nullopt;
  }

  // INVARIANT: A paint from `context-fill` or `context-stroke` is evaluated in the space of the
  // context element, so `objectBoundingBox` refers to the box of that element and not of the path.
  const Box2d& referenceBounds = ref.contextRemap ? ref.contextRemap->contextBounds : pathBounds;
  if (GradientPaintsNothing(handle, *computedGradient, referenceBounds)) {
    return std::nullopt;
  }

  const bool objectBoundingBox =
      computedGradient->gradientUnits == GradientUnits::ObjectBoundingBox;
  const Box2d& userSpaceViewBox = computedGradient->userSpaceViewBox.value_or(viewBox);
  const std::optional<Transform2d> pathFromGradientUnits =
      resolveGradientPathTransform(handle, ref, objectBoundingBox, referenceBounds,
                                   userSpaceViewBox, computedGradient->fontMetrics);
  if (!pathFromGradientUnits.has_value() && computedGradient->stops.size() != 1) {
    lost = true;
    return std::nullopt;
  }

  if (!drawBudget.reserve({.gradientStops = computedGradient->stops.size()})) {
    return std::nullopt;
  }
  std::vector<tiny_skia::GradientStop> stops;
  stops.reserve(computedGradient->stops.size());
  for (const GradientStop& stop : computedGradient->stops) {
    stops.push_back(tiny_skia::GradientStop::create(
        stop.offset, toTinyColor(stop.color.resolve(currentColor, stop.opacity * opacity))));
  }

  return MakeLinearOrRadialShader(handle, *computedGradient, userSpaceViewBox,
                                  pathFromGradientUnits.value_or(Transform2d()), std::move(stops),
                                  lost);
}

std::optional<tiny_skia::Shader> instantiateInlineLinearGradient(
    const InlineGradient& gradient, std::vector<tiny_skia::GradientStop> stops,
    tiny_skia::SpreadMode spread, bool& lost) {
  const tiny_skia::Point tinyStart = toTinyPoint(gradient.start);
  const tiny_skia::Point tinyEnd = toTinyPoint(gradient.end);
  const float length = (tinyEnd - tinyStart).length();
  if (!std::isfinite(length)) {
    lost = true;
    return std::nullopt;
  }
  if (length <= tiny_skia::kDegenerateThreshold) {
    return tiny_skia::Shader(stops.back().color);
  }
  auto shader = tiny_skia::LinearGradient::create(tinyStart, tinyEnd, std::move(stops), spread,
                                                  tiny_skia::Transform::identity());
  if (!shader.has_value()) {
    lost = true;
    return std::nullopt;
  }
  return finishGradientShader(std::move(*shader), gradient.colorInterpolation);
}

std::optional<tiny_skia::Shader> instantiateInlineRadialGradient(
    const InlineGradient& gradient, std::vector<tiny_skia::GradientStop> stops,
    tiny_skia::SpreadMode spread, bool& lost) {
  if (!std::isfinite(gradient.radius) || !std::isfinite(gradient.focalRadius) ||
      gradient.radius < 0.0 || gradient.focalRadius < 0.0) {
    return std::nullopt;
  }
  if (NearZero(gradient.radius)) {
    return tiny_skia::Shader(stops.back().color);
  }
  if (radialCirclesCoincide(gradient.start, gradient.radius, gradient.focal,
                            gradient.focalRadius)) {
    return std::nullopt;
  }
  auto shader = tiny_skia::RadialGradient::create(
      toTinyPoint(gradient.focal), NarrowToFloat(gradient.focalRadius), toTinyPoint(gradient.start),
      NarrowToFloat(gradient.radius), std::move(stops), spread, tiny_skia::Transform::identity());
  if (!shader.has_value()) {
    lost = true;
    return std::nullopt;
  }
  return finishGradientShader(std::move(*shader), gradient.colorInterpolation);
}

std::optional<tiny_skia::Shader> instantiateInlineGradientShader(RendererDrawBudget& drawBudget,
                                                                 const InlineGradient& gradient,
                                                                 const css::RGBA& currentColor,
                                                                 float opacity, bool& lost) {
  lost = false;
  if (gradient.stops.empty() || !drawBudget.reserve({.gradientStops = gradient.stops.size()})) {
    return std::nullopt;
  }
  std::vector<tiny_skia::GradientStop> stops;
  stops.reserve(gradient.stops.size());
  float minOffset = 0.0f;
  for (const GradientStop& stop : gradient.stops) {
    minOffset = std::max(std::clamp(stop.offset, 0.0f, 1.0f), minOffset);
    stops.push_back(tiny_skia::GradientStop::create(
        minOffset, toTinyColor(stop.color.resolve(currentColor, stop.opacity * opacity))));
  }
  if (stops.size() == 1) {
    return tiny_skia::Shader(stops.front().color);
  }
  const tiny_skia::SpreadMode spread = toTinySpreadMode(gradient.spreadMethod);
  return gradient.type == InlineGradient::Type::Linear
             ? instantiateInlineLinearGradient(gradient, std::move(stops), spread, lost)
             : instantiateInlineRadialGradient(gradient, std::move(stops), spread, lost);
}

/// Fill \p paint with the gradient of a color glyph's layer.
/// @param paint Paint that gets the gradient.
/// @param drawBudget Budget that the stops are charged to.
/// @param cssMaskWorkBudget Budget that records a gradient which cannot be drawn.
/// @param gradient Gradient whose stops have their final colors.
/// @param localFromGradient Transform of the gradient.
/// @return The paint, or `std::nullopt` if there is nothing to draw.
std::optional<tiny_skia::Paint> MakeColrGradientPaint(tiny_skia::Paint paint,
                                                      RendererDrawBudget& drawBudget,
                                                      RendererCssMaskWorkBudget& cssMaskWorkBudget,
                                                      const InlineGradient& gradient,
                                                      const Transform2d& localFromGradient) {
  bool lost = false;
  std::optional<tiny_skia::Shader> shader =
      instantiateInlineGradientShader(drawBudget, gradient, css::RGBA(0, 0, 0, 0), 1.0f, lost);
  if (!shader) {
    if (lost && CanLeaveMark(gradient, css::RGBA(), 1.0)) {
      cssMaskWorkBudget.recordRefusal();
    }
    return std::nullopt;
  }
  tiny_skia::transformShader(*shader, toTinyTransform(localFromGradient));
  paint.shader = std::move(*shader);
  return paint;
}

std::optional<tiny_skia::Paint> tryMakeInlineGradientPaint(
    tiny_skia::Paint paint, RendererDrawBudget& drawBudget,
    RendererCssMaskWorkBudget& cssMaskWorkBudget, const components::ResolvedPaintServer& server,
    const css::RGBA& currentColor, float opacity) {
  const auto* inlineGradient = std::get_if<std::shared_ptr<const InlineGradient>>(&server);
  if (inlineGradient == nullptr || *inlineGradient == nullptr) {
    return std::nullopt;
  }
  bool lost = false;
  if (std::optional<tiny_skia::Shader> shader = instantiateInlineGradientShader(
          drawBudget, **inlineGradient, currentColor, opacity, lost)) {
    paint.shader = std::move(*shader);
    return paint;
  }
  if (lost && CanLeaveMark(server, currentColor, opacity)) {
    cssMaskWorkBudget.recordRefusal();
  }
  return std::nullopt;
}

/// Bounds of \p path, or an empty box if \p paint has no reference to a paint server, which is all
/// that needs them. A path does not cache its bounds.
Box2d PaintServerBounds(const Path& path, const PaintParams& paint) {
  const bool forFill = paint.drawFillComponent &&
                       std::holds_alternative<components::PaintResolvedReference>(paint.fill);
  const bool forStroke = paint.drawStrokeComponent &&
                         std::holds_alternative<components::PaintResolvedReference>(paint.stroke);
  return forFill || forStroke ? path.bounds() : Box2d();
}

/// Furthest box that a stroke of \p bounds can reach.
Box2d StrokeBounds(const Box2d& bounds, const StrokeParams& stroke) {
  return bounds.inflatedBy(stroke.strokeWidth * std::max(1.0, stroke.miterLimit));
}

tiny_skia::Paint makeBasePaint(bool antialias) {
  tiny_skia::Paint paint;
  paint.antiAlias = antialias;
  // Quantize opaque SourceOver partial-coverage edges to 8-bit before blending so flat renders
  // match 8-bit premultiplied compositor tile composition at 0-LSB identity.
  paint.quantizeSourceOverCoverage = true;
  return paint;
}

bool masksEqual(const tiny_skia::Mask& lhs, const tiny_skia::Mask& rhs) {
  const std::span<const std::uint8_t> lhsData = lhs.data();
  const std::span<const std::uint8_t> rhsData = rhs.data();
  return lhs.size() == rhs.size() && lhsData.size() == rhsData.size() &&
         std::equal(lhsData.begin(), lhsData.end(), rhsData.begin());
}

/// True when a paint borrows its pixels from a pattern tile.
///
/// Those pixels are rebuilt per use and live outside the paint, so coverage recorded under one
/// cannot be shown to still describe the next draw. Such a draw is left to rasterize.
bool paintBorrowsPattern(const tiny_skia::Paint& paint) {
  return std::holds_alternative<tiny_skia::Pattern>(paint.shader);
}

/// Draws one fill or stroke pass, replaying retained coverage when it still applies.
///
/// @param slot Retained storage for this pass, or null to rasterize unconditionally.
/// @param key Inputs the recorded coverage depends on.
/// @param pixmap Surface the pass draws onto.
/// @param mask Clip mask in effect, applied per blit by the pipeline rather than baked into
///   coverage, so a replay must be handed the same one a fresh draw would get.
/// @param stats Counters describing what happened.
/// @param drawFresh Performs the ordinary draw.
/// @param drawCapturing Performs the same draw through a capture, returning false when the
///   draw could not be recorded. The pixels are painted either way.
/// @param work Counts the shapes that cannot be drawn. A pass that loses one is not recorded.
template <typename DrawFresh, typename DrawCapturing>
void drawRetainablePass(RetainedSpanSlot* slot, const RetainedSpanKey& key,
                        tiny_skia::MutablePixmapView& pixmap, const tiny_skia::Mask* mask,
                        RetainedSpanStats& stats, const RendererCssMaskWorkBudget& work,
                        DrawFresh&& drawFresh, DrawCapturing&& drawCapturing) {
  if (slot == nullptr) {
    ++stats.bypassedDraws;
    drawFresh();
    return;
  }

  if (slot->valid && slot->key == key) {
    if (tiny_skia::SpanCapture::replay(pixmap, slot->capture.spans(), slot->capture.paint(),
                                       mask)) {
      ++stats.replayedDraws;
      return;
    }

    // INVARIANT: A recording made against a surface of another size is refused. Draw the shape
    // again, or it would be missing.
    ++stats.refusedReplays;
    slot->invalidate();
  }

  if (slot->valid) {
    ++stats.invalidatedDraws;
    slot->invalidate();
  }

  // INVARIANT: A pass that lost a shape is not recorded, because a replay counts no refusal. This
  // is only a precaution: a draw into a mask is never retained, so no replay reaches one.
  const std::uint64_t refusalsBefore = work.refusals;
  const bool recorded = drawCapturing(slot->capture) && work.refusals == refusalsBefore;
  if (recorded) {
    slot->valid = true;
    slot->key = key;
    ++stats.capturedDraws;
  } else {
    // INVARIANT: A pass that cannot be recorded gives its storage back, or the document would be
    // charged for it.
    slot->capture.release();
    ++stats.unrecordableDraws;
  }
}

std::optional<tiny_skia::Mask> createMaskForSize(std::uint32_t width, std::uint32_t height) {
  return tiny_skia::Mask::fromSize(width, height);
}

/// Lowers the coverage of \p dst to that of \p src, only at \p pixels.
/// @param dst Mask to change. @param src Mask of the same size; another size changes nothing.
/// @param pixels Whole pixels inside both masks.
void intersectMaskPixels(tiny_skia::Mask& dst, const tiny_skia::Mask& src, const Box2d& pixels) {
  if (dst.size() != src.size()) {
    return;
  }

  std::span<std::uint8_t> dstData = dst.data();
  std::span<const std::uint8_t> srcData = src.data();
  const auto left = static_cast<std::size_t>(pixels.topLeft.x);
  const auto right = static_cast<std::size_t>(pixels.bottomRight.x);
  for (auto y = static_cast<std::size_t>(pixels.topLeft.y);
       y < static_cast<std::size_t>(pixels.bottomRight.y); ++y) {
    for (std::size_t i = y * dst.width() + left; i < y * dst.width() + right; ++i) {
      dstData[i] = std::min(dstData[i], srcData[i]);
    }
  }
}

void intersectMaskInPlace(tiny_skia::Mask& dst, const tiny_skia::Mask& src) {
  intersectMaskPixels(
      dst, src,
      Box2d({0.0, 0.0}, {static_cast<double>(dst.width()), static_cast<double>(dst.height())}));
}

const tiny_skia::Mask* mergeMaskBoundsWithOuterClip(tiny_skia::Mask& maskAlpha,
                                                    tiny_skia::Mask& boundsMask,
                                                    const tiny_skia::Mask* outerClip) {
  if (outerClip == nullptr) {
    // No outer clip: intersect mask artwork and mask region with min so a shared edge
    // between mask artwork and maskBounds counts once.
    intersectMaskInPlace(maskAlpha, boundsMask);
    return nullptr;
  }
  if (boundsMask.size() != maskAlpha.size() || boundsMask.size() != outerClip->size()) {
    intersectMaskInPlace(maskAlpha, boundsMask);
    return outerClip;
  }
  auto maskData = maskAlpha.data();
  auto boundsData = boundsMask.data();
  const auto clipData = outerClip->data();
  for (std::size_t i = 0; i < boundsData.size(); ++i) {
    if (clipData[i] == 255u) {
      // Strictly inside the outer clip: intersect mask artwork and mask region with min
      // so a shared artwork/region edge counts once.
      maskData[i] = std::min(maskData[i], boundsData[i]);
      boundsData[i] = 255u;
    } else {
      // On or outside an outer clip edge: combine the two geometric clips with min so a
      // shared clip edge counts once, then multiply by maskAlpha below.
      boundsData[i] = std::min(boundsData[i], clipData[i]);
    }
  }
  return &boundsMask;
}

void unionMaskInPlace(tiny_skia::Mask& dst, const tiny_skia::Mask& src) {
  if (dst.size() != src.size()) {
    return;
  }

  std::span<std::uint8_t> dstData = dst.data();
  std::span<const std::uint8_t> srcData = src.data();
  for (std::size_t i = 0; i < dstData.size(); ++i) {
    dstData[i] = std::max(dstData[i], srcData[i]);
  }
}

Transform2d scaleTransformOutput(const Transform2d& transform, const Vector2d& scale) {
  Transform2d result = transform;
  result.data[0] *= scale.x;
  result.data[2] *= scale.x;
  result.data[4] *= scale.x;
  result.data[1] *= scale.y;
  result.data[3] *= scale.y;
  result.data[5] *= scale.y;
  return result;
}

/// All pixels of \p mask.
Box2d WholeMask(const tiny_skia::Mask& mask) {
  return Box2d({0.0, 0.0}, {static_cast<double>(mask.width()), static_cast<double>(mask.height())});
}

/// The whole pixels of \p mask that filling \p rect can cover, or all pixels when that is not
/// known.
///
/// The corners are used only below 2^20, where a float is exact to 1/8 pixel or better.
/// Antialiasing reaches less than one pixel beyond the shape. The margin of two pixels covers both.
///
/// Moving the rectangle by the top left of the result is exact: the result starts at zero, or left
/// of and above every corner, so no coordinate gets larger.
/// @param mask Mask that is drawn into. @param rect Rectangle in its own coordinates.
/// @param deviceFromRect Transform from the rectangle to the pixels of the mask.
Box2d MaskPixelsOfRect(const tiny_skia::Mask& mask, const Box2d& rect,
                       const Transform2d& deviceFromRect) {
  const Box2d whole = WholeMask(mask);
  const std::optional<tiny_skia::Rect> tinyRect = toTinyRect(rect);
  if (!tinyRect.has_value()) {
    return whole;
  }
  std::array<tiny_skia::Point, 4> corners{{{tinyRect->left(), tinyRect->top()},
                                           {tinyRect->right(), tinyRect->top()},
                                           {tinyRect->right(), tinyRect->bottom()},
                                           {tinyRect->left(), tinyRect->bottom()}}};
  toTinyTransform(deviceFromRect).mapPoints(corners);

  constexpr float kMaximumCoordinate = 1u << 20;
  Box2d pixels = Box2d::CreateEmpty(Vector2d(corners[0].x, corners[0].y));
  for (const tiny_skia::Point& corner : corners) {
    if (!(std::abs(corner.x) < kMaximumCoordinate) || !(std::abs(corner.y) < kMaximumCoordinate)) {
      return whole;
    }
    pixels.addPoint(Vector2d(corner.x, corner.y));
  }
  const auto clampTo = [&](double x, double y) {
    return Vector2d(std::clamp(x, 0.0, whole.width()), std::clamp(y, 0.0, whole.height()));
  };
  constexpr double kMargin = 2.0;
  return Box2d(
      clampTo(std::floor(pixels.topLeft.x) - kMargin, std::floor(pixels.topLeft.y) - kMargin),
      clampTo(std::ceil(pixels.bottomRight.x) + kMargin,
              std::ceil(pixels.bottomRight.y) + kMargin));
}

/// The coverage of one row of \p pixels in \p mask.
/// @param mask Mask to read or change. @param pixels Whole pixels inside the mask.
/// @param row Row, counted from the top of \p pixels.
std::span<std::uint8_t> MaskRow(tiny_skia::Mask& mask, const Box2d& pixels, std::size_t row) {
  const std::size_t begin = (static_cast<std::size_t>(pixels.topLeft.y) + row) * mask.width() +
                            static_cast<std::size_t>(pixels.topLeft.x);
  return mask.data().subspan(begin, static_cast<std::size_t>(pixels.width()));
}

/// Sets the coverage of \p mask to zero at \p pixels, which are whole pixels inside the mask.
void ClearMaskPixels(tiny_skia::Mask& mask, const Box2d& pixels) {
  for (std::size_t row = 0; row < static_cast<std::size_t>(pixels.height()); ++row) {
    std::ranges::fill(MaskRow(mask, pixels, row), 0);
  }
}

// INVARIANT: The mask is zero everywhere before the call.
void drawRectIntoMask(tiny_skia::Mask& mask, const Box2d& rect, const Transform2d& deviceFromRect,
                      bool antialias, tiny_skia::LinearPathBudget& polygonBudget) {
  const std::optional<tiny_skia::Rect> tinyRect =
      ToDrawnRect(rect, /*outset=*/0.0, deviceFromRect, mask.size(), &polygonBudget);
  if (!tinyRect.has_value()) {
    return;
  }

  const Box2d pixels = MaskPixelsOfRect(mask, rect, deviceFromRect);
  std::optional<tiny_skia::Mask> drawn = tiny_skia::Mask::fromSize(
      static_cast<std::uint32_t>(pixels.width()), static_cast<std::uint32_t>(pixels.height()));
  const tiny_skia::Path localPath = tiny_skia::Path::fromRect(*tinyRect);
  const std::optional<tiny_skia::Path> path = localPath.transform(toTinyTransform(deviceFromRect));
  if (!path.has_value()) {
    // INVARIANT: The corners are not finite, so this draws nothing. It counts the lost path.
    mask.fillPath(localPath, tiny_skia::FillRule::Winding, antialias,
                  toTinyTransform(deviceFromRect), &polygonBudget);
    return;
  }
  if (!drawn.has_value()) {
    return;
  }
  drawn->fillPath(*path, tiny_skia::FillRule::Winding, antialias,
                  tiny_skia::Transform::fromTranslate(NarrowToFloat(-pixels.topLeft.x),
                                                      NarrowToFloat(-pixels.topLeft.y)),
                  &polygonBudget);
  for (std::size_t row = 0; row < drawn->height(); ++row) {
    std::ranges::copy(MaskRow(*drawn, WholeMask(*drawn), row), MaskRow(mask, pixels, row).begin());
  }
}

// Exact rectangle recognition is limited to one simple contour and its actual segment order.
bool HasRectangleContour(const Path& path) {
  constexpr std::array kRectVerbs{Path::Verb::MoveTo, Path::Verb::LineTo, Path::Verb::LineTo,
                                  Path::Verb::LineTo};
  const auto points = path.points();
  const auto commands = path.commands();
  if (points.size() != 4 || commands.size() != 5 || commands.back().verb != Path::Verb::ClosePath) {
    return false;
  }
  for (size_t index = 0; index < kRectVerbs.size(); ++index) {
    if (commands[index].verb != kRectVerbs[index] || commands[index].pointIndex != index) {
      return false;
    }
  }
  return true;
}

std::optional<Box2d> SingleRectPath(const Path& path) {
  if (!HasRectangleContour(path)) {
    return std::nullopt;
  }
  const auto points = path.points();
  const auto aligned = [](const Vector2d& a, const Vector2d& b, bool horizontal) {
    return horizontal ? a.y == b.y && a.x != b.x : a.x == b.x && a.y != b.y;
  };
  const bool horizontal = points[0].y == points[1].y;
  if (!aligned(points[0], points[1], horizontal) || !aligned(points[1], points[2], !horizontal) ||
      !aligned(points[2], points[3], horizontal) || !aligned(points[3], points[0], !horizontal)) {
    return std::nullopt;
  }
  return path.bounds();
}

std::optional<Box2d> ProjectAxisAlignedRect(const Box2d& rect, const Transform2d& deviceFromLocal) {
  if (deviceFromLocal.data[1] != 0.0 || deviceFromLocal.data[2] != 0.0 ||
      deviceFromLocal.data[0] == 0.0 || deviceFromLocal.data[3] == 0.0) {
    return std::nullopt;
  }
  const Box2d projected = deviceFromLocal.transformBox(rect);
  if (!toTinyRect(projected)) {
    return std::nullopt;
  }
  return projected;
}

Box2d IntersectClipRects(const Box2d& lhs, const Box2d& rhs) {
  const Vector2d topLeft(std::max(lhs.topLeft.x, rhs.topLeft.x),
                         std::max(lhs.topLeft.y, rhs.topLeft.y));
  return Box2d(topLeft,
               Vector2d(std::max(topLeft.x, std::min(lhs.bottomRight.x, rhs.bottomRight.x)),
                        std::max(topLeft.y, std::min(lhs.bottomRight.y, rhs.bottomRight.y))));
}

std::optional<Box2d> RectangularClipInDevice(const ResolvedClip& clip,
                                             const Transform2d& deviceFromLocal) {
  if (clip.mask) {
    return std::nullopt;
  }
  if (clip.clipPaths.empty()) {
    return clip.clipRect ? ProjectAxisAlignedRect(*clip.clipRect, deviceFromLocal) : std::nullopt;
  }
  const ClipPathShape& shape = clip.clipPaths.front();
  if (clip.clipPaths.size() != 1 || shape.layer != 0 || shape.groupPathCount != 0) {
    return std::nullopt;
  }
  const auto path = SingleRectPath(shape.path);
  if (!path) {
    return std::nullopt;
  }
  const auto devicePath = ProjectAxisAlignedRect(
      *path, shape.parentFromEntity * clip.clipPathUnitsTransform * deviceFromLocal);
  if (!clip.clipRect) {
    return devicePath;
  }
  const auto deviceRect = ProjectAxisAlignedRect(*clip.clipRect, deviceFromLocal);
  return devicePath && deviceRect ? std::optional(IntersectClipRects(*devicePath, *deviceRect))
                                  : std::nullopt;
}

bool SameClipRect(const std::optional<Box2d>& a, const std::optional<Box2d>& b) {
  if (!a || !b) {
    return a.has_value() == b.has_value();
  }
  return a->topLeft.x == b->topLeft.x && a->topLeft.y == b->topLeft.y &&
         a->bottomRight.x == b->bottomRight.x && a->bottomRight.y == b->bottomRight.y;
}

void LogClipMaskHeader(const ResolvedClip& clip, const Transform2d& deviceFromLocal) {
  std::cout << "[TinySkia::buildClipMask] clipRect=";
  if (clip.clipRect.has_value()) {
    std::cout << *clip.clipRect;
  } else {
    std::cout << "none";
  }
  std::cout << " clipPaths=" << clip.clipPaths.size() << "\n  currentTransform=" << deviceFromLocal
            << "  clipPathUnitsTransform=" << clip.clipPathUnitsTransform;
}

std::optional<tiny_skia::Mask> CombineClipMasks(std::optional<tiny_skia::Mask> rectMask,
                                                std::optional<tiny_skia::Mask> pathMask) {
  if (!rectMask.has_value()) {
    return pathMask;
  }
  if (pathMask.has_value()) {
    intersectMaskInPlace(*rectMask, *pathMask);
  }
  return rectMask;
}

class ClipMaskBuilder {
public:
  ClipMaskBuilder(RendererSurfaceBudget& surfaceBudget, tiny_skia::LinearPathBudget& polygonBudget,
                  int width, int height, const Transform2d& clipPathUnitsTransform,
                  const Transform2d& deviceFromLocal, bool antialias, bool verbose)
      : surfaceBudget_(surfaceBudget),
        polygonBudget_(polygonBudget),
        width_(width),
        height_(height),
        clipPathUnitsTransform_(clipPathUnitsTransform),
        deviceFromLocal_(deviceFromLocal),
        antialias_(antialias),
        verbose_(verbose) {}

  std::optional<tiny_skia::Mask> buildRect(const std::optional<Box2d>& rect) {
    if (!rect.has_value()) {
      return std::nullopt;
    }
    std::optional<tiny_skia::Mask> mask = createMask();
    if (mask.has_value()) {
      drawRectIntoMask(*mask, *rect, deviceFromLocal_, antialias_, polygonBudget_);
    }
    return mask;
  }

  std::optional<tiny_skia::Mask> buildPaths(std::span<const ClipPathShape> paths) {
    if (paths.empty()) {
      return std::nullopt;
    }
    paths_ = paths;
    index_ = static_cast<std::ptrdiff_t>(paths.size()) - 1;
    auto result = buildLayer(paths.back().layer, 0);
    allocationFailed_ = allocationFailed_ || index_ != -1;
    return allocationFailed_ ? std::nullopt : std::move(result);
  }

  bool allocationFailed() const { return allocationFailed_; }

private:
  std::optional<tiny_skia::Mask> createMask() {
    if (!surfaceBudget_.reserve(width_, height_, /*surfaceCount=*/1, /*bytesPerPixel=*/1)) {
      allocationFailed_ = true;
      return std::nullopt;
    }
    std::optional<tiny_skia::Mask> mask =
        createMaskForSize(static_cast<std::uint32_t>(width_), static_cast<std::uint32_t>(height_));
    if (!mask.has_value()) {
      allocationFailed_ = true;
      return std::nullopt;
    }
    return mask;
  }

  std::optional<tiny_skia::Mask> renderShape(const ClipPathShape& shape) {
    std::optional<tiny_skia::Mask> shapeMask = createMask();
    if (!shapeMask.has_value()) {
      return std::nullopt;
    }

    const tiny_skia::Path path =
        toTinyPath(shape.path, TinyPathCloseBehavior::Preserve, TinyPathContourClosure::Implicit);
    if (path.empty()) {
      if (verbose_) {
        std::cout << "\n  shape layer=" << shape.layer << " empty path";
      }
      return shapeMask;
    }

    const Transform2d clipPathTransform =
        shape.parentFromEntity * clipPathUnitsTransform_ * deviceFromLocal_;
    if (verbose_) {
      const Box2d pathBounds = shape.path.bounds();
      std::cout << "\n  shape layer=" << shape.layer << " bounds=" << pathBounds
                << "\n    parentFromEntity=" << shape.parentFromEntity
                << "    combinedTransform=" << clipPathTransform
                << "    transformedBounds=" << clipPathTransform.transformBox(pathBounds);
    }
    shapeMask->fillPath(path, toTinyFillRule(shape.fillRule), antialias_,
                        toTinyTransform(clipPathTransform), &polygonBudget_);
    return shapeMask;
  }

  std::optional<tiny_skia::Mask> buildShapeMask(const ClipPathShape& shape,
                                                std::ptrdiff_t lowerBound) {
    if (shape.groupPathCount == 0) {
      return renderShape(shape);
    }
    if (shape.groupPathCount > static_cast<std::size_t>(index_ - lowerBound + 1) ||
        paths_[static_cast<std::size_t>(index_)].layer <= shape.layer) {
      allocationFailed_ = true;
      return std::nullopt;
    }
    const std::ptrdiff_t groupBegin =
        index_ + 1 - static_cast<std::ptrdiff_t>(shape.groupPathCount);
    auto result = buildLayer(paths_[static_cast<std::size_t>(index_)].layer, groupBegin);
    allocationFailed_ = allocationFailed_ || index_ != groupBegin - 1;
    return result;
  }

  std::optional<tiny_skia::Mask> buildLayer(int layer, std::ptrdiff_t lowerBound) {
    if (depth_ >= RendererSurfaceBudget::kMaximumSurfaces) {
      allocationFailed_ = true;
      return std::nullopt;
    }
    ++depth_;
    std::optional<tiny_skia::Mask> layerMask;
    while (!allocationFailed_ && index_ >= lowerBound &&
           paths_[static_cast<std::size_t>(index_)].layer == layer) {
      const ClipPathShape& shape = paths_[static_cast<std::size_t>(index_--)];
      std::optional<tiny_skia::Mask> shapeMask = buildShapeMask(shape, lowerBound);

      if (shapeMask.has_value() && index_ >= lowerBound &&
          paths_[static_cast<std::size_t>(index_)].layer > layer) {
        std::optional<tiny_skia::Mask> nestedMask =
            buildLayer(paths_[static_cast<std::size_t>(index_)].layer, lowerBound);
        if (nestedMask.has_value()) {
          intersectMaskInPlace(*shapeMask, *nestedMask);
        }
      }

      if (!shapeMask.has_value()) {
        continue;
      }
      if (!layerMask.has_value()) {
        layerMask = std::move(shapeMask);
      } else {
        unionMaskInPlace(*layerMask, *shapeMask);
      }
    }
    --depth_;
    return layerMask;
  }

  RendererSurfaceBudget& surfaceBudget_;
  tiny_skia::LinearPathBudget& polygonBudget_;
  int width_;
  int height_;
  Transform2d clipPathUnitsTransform_;
  Transform2d deviceFromLocal_;
  bool antialias_;
  bool verbose_;
  bool allocationFailed_ = false;
  std::span<const ClipPathShape> paths_;
  std::ptrdiff_t index_ = -1;
  std::size_t depth_ = 0;
};

#ifdef DONNER_FILTERS_ENABLED
// Blur implementation moved to tiny_skia::filter::gaussianBlur (GaussianBlur.h).

std::optional<int> CheckedFilterRasterDimension(double value) {
  if (!std::isfinite(value) || value <= 0.0 ||
      value > static_cast<double>(components::kMaximumFilterSurfaceDimension)) {
    return std::nullopt;
  }
  return std::max(1, static_cast<int>(std::ceil(value)));
}

struct LocalFilterRasterGeometry {
  double scaleX = 1.0;
  double scaleY = 1.0;
  double blurPadding = 0.0;
  Box2d paddedRegion;
  int width = 0;
  int height = 0;
};

std::optional<LocalFilterRasterGeometry> ComputeLocalFilterRasterGeometry(
    const components::FilterGraph& filterGraph, const std::optional<Box2d>& filterRegion,
    const Transform2d& deviceFromFilter, bool fullExecutionFits) {
  if (!UsesTransformedBlurPath(filterGraph, filterRegion, deviceFromFilter, fullExecutionFits)) {
    return std::nullopt;
  }
  const Vector2d localScale = TransformedPathLocalScale(deviceFromFilter);
  const double scaleX = localScale.x;
  const double scaleY = localScale.y;
  const double blurPadding = ComputeTransformedBlurPadding(filterGraph);
  const Box2d paddedRegion(filterRegion->topLeft - Vector2d(blurPadding, blurPadding),
                           filterRegion->bottomRight + Vector2d(blurPadding, blurPadding));
  const std::optional<int> width = CheckedFilterRasterDimension(paddedRegion.width() * scaleX);
  const std::optional<int> height = CheckedFilterRasterDimension(paddedRegion.height() * scaleY);
  if (!width || !height) {
    return std::nullopt;
  }
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(*width) * static_cast<std::uint64_t>(*height);
  if (pixels > components::kMaximumFilterSurfacePixels) {
    return std::nullopt;
  }
  return LocalFilterRasterGeometry{scaleX, scaleY, blurPadding, paddedRegion, *width, *height};
}

std::optional<std::uint64_t> ComputeLocalFilterPixels(const components::FilterGraph& filterGraph,
                                                      const std::optional<Box2d>& filterRegion,
                                                      const Transform2d& deviceFromFilter,
                                                      bool fullExecutionFits) {
  const std::optional<LocalFilterRasterGeometry> geometry = ComputeLocalFilterRasterGeometry(
      filterGraph, filterRegion, deviceFromFilter, fullExecutionFits);
  if (!geometry.has_value()) {
    return std::nullopt;
  }
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(geometry->width) * static_cast<std::uint64_t>(geometry->height);
  if (!components::FilterGraphFitsExecutionBudget(
          filterGraph, pixels, components::FilterMemoryModel::CpuFloatNamedResults)) {
    return std::nullopt;
  }
  return pixels;
}

#endif  // DONNER_FILTERS_ENABLED

}  // namespace

struct RendererTinySkia::DashedPathWorkBudget {
  void reset() {
    measureSteps = 0;
    rejected = false;
  }

  /// Curve-measurement steps dashes may still take in this frame; zero once rejected.
  [[nodiscard]] std::size_t remainingMeasureSteps() const {
    return rejected || measureSteps >= maximumMeasureSteps ? 0 : maximumMeasureSteps - measureSteps;
  }

  /// Charges the curve-measurement steps a dash took, or latches rejection past the frame cap.
  [[nodiscard]] bool reserveMeasureSteps(std::size_t count) {
    if (count > remainingMeasureSteps()) {
      rejected = true;
      return false;
    }
    measureSteps += count;
    return true;
  }

  /// The curve measurement dashes need is counted apart from \ref
  /// RendererDrawBudget::reserveDashWork: the units differ, and sharing one counter would let
  /// measurement crowd out the dashes it serves.
  std::size_t maximumMeasureSteps = kMaximumTinySkiaDashMeasureSteps;
  std::size_t measureSteps = 0;
  bool rejected = false;
};

RendererTinySkia::RendererTinySkia(bool verbose)
    : verbose_(verbose), dashedPathWorkBudget_(std::make_shared<DashedPathWorkBudget>()) {
  polygonBudget_->countLostPathsIn(&cssMaskWorkBudget_->refusals);
}

RendererTinySkia::RendererTinySkia(const RendererOptions& options)
    : RendererTinySkia(options.verbose) {
  setPreparationScheduler(GivenPreparationScheduler(options));
}

RendererTinySkia::~RendererTinySkia() = default;
RendererTinySkia::RendererTinySkia(RendererTinySkia&&) noexcept = default;
RendererTinySkia& RendererTinySkia::operator=(RendererTinySkia&&) noexcept = default;

void RendererTinySkia::draw(SVGDocument& document) {
  drawDocument(document, nullptr);
}

void RendererTinySkia::draw(SVGDocument& document, ParseWarningSink& warningSink) {
  drawDocument(document, &warningSink);
}

void RendererTinySkia::drawDocument(SVGDocument& document, ParseWarningSink* warningSink) {
  {
    // Held only for this setup: the driver takes the access that the frame needs, for as long as
    // it needs it.
    const DocumentWriteAccess access = document.writeAccess();
    if (retainedSpansEnabled_) {
      // Connect the geometry-invalidation listener before the driver instantiates the render
      // tree, so a shape whose outline changed between draws drops its recording before this
      // frame could replay it.
      EnsureRetainedSpanInvalidationWired(document.registry());
    } else {
      // Retained entries live on the document, not on the renderer that made them, so a renderer
      // that stops retaining has to hand them back. Otherwise turning retention off leaves the
      // document holding coverage nothing will ever replay.
      ClearRetainedSpans(document.registry());
    }
  }

  RendererDriver driver(*this, verbose_, nullptr, nullptr, warningSink);
  driver.draw(document);
}

void RendererTinySkia::prepareRetainedClipEpochBudget(int pixelWidth, int pixelHeight) {
  const tiny_skia::IntSize admittedFrameSize(static_cast<std::uint32_t>(pixelWidth),
                                             static_cast<std::uint32_t>(pixelHeight));
  if (admittedFrameSize != previousFrameSize_) {
    clipEpochSlots_.clear();
  }

  clipEpochRetentionActive_ = false;
  if (!retainedSpansEnabled_ || pixelWidth <= 0 || pixelHeight <= 0) {
    clipEpochSlots_.clear();
    return;
  }

  RendererSurfaceBudget withClipEpochEnvelope = *surfaceBudget_;
  if (withClipEpochEnvelope.reserve(pixelWidth, pixelHeight, kMaxRetainedClipDepth,
                                    /*bytesPerPixel=*/1)) {
    *surfaceBudget_ = withClipEpochEnvelope;
    clipEpochRetentionActive_ = true;
  } else {
    clipEpochSlots_.clear();
  }
}

void RendererTinySkia::resetOwnedFrameBudgets() {
  if (ownsDrawBudget_) {
    drawBudget_->reset();
    dashedPathWorkBudget_->reset();
    polygonBudget_->reset();
  }
  if (ownsTextMaterializationBudget_) {
    textMaterializationBudget_->reset();
  }
  if (ownsSurfaceBudget_) {
    surfaceBudget_->reset();
  }
  if (ownsFilterExecutionBudget_) {
    filterExecutionBudget_->reset();
  }
  if (ownsFilterPreparationBudget_) {
    filterPreparationBudget_->reset();
  }
  if (ownsCssMaskWorkBudget_) {
    cssMaskWorkBudget_->reset();
  }
}

void RendererTinySkia::beginFrameResourceScope() {
  if (frameResourceScopeDepth_ == 0) {
    resetOwnedFrameBudgets();
  }
  ++frameResourceScopeDepth_;
}

void RendererTinySkia::endFrameResourceScope() {
  UTILS_RELEASE_ASSERT(frameResourceScopeDepth_ > 0);
  --frameResourceScopeDepth_;
}

std::function<void()> RendererTinySkia::frameUsageRestorer() {
  return [this, draws = *drawBudget_, dashes = *dashedPathWorkBudget_, polygons = *polygonBudget_,
          text = *textMaterializationBudget_, filters = *filterExecutionBudget_] {
    *drawBudget_ = draws;
    *dashedPathWorkBudget_ = dashes;
    *polygonBudget_ = polygons;
    *textMaterializationBudget_ = text;
    *filterExecutionBudget_ = filters;
  };
}

void RendererTinySkia::beginFrame(const RenderViewport& viewport) {
  viewport_ = viewport;
  if (frameResourceScopeDepth_ == 0) {
    resetOwnedFrameBudgets();
  }
  int pixelWidth = CheckedPixelDimension(viewport.size.x, viewport.devicePixelRatio).value_or(0);
  int pixelHeight = CheckedPixelDimension(viewport.size.y, viewport.devicePixelRatio).value_or(0);
  if (!surfaceBudget_->reserve(pixelWidth, pixelHeight)) {
    pixelWidth = 0;
    pixelHeight = 0;
  }

  prepareRetainedClipEpochBudget(pixelWidth, pixelHeight);

  // INVARIANT: A frame starts transparent, also when it keeps the buffer of the previous frame. The
  // buffer is kept for an unchanged size, because a new one costs an allocation and a page fault
  // for each of its pages.
  const bool frameSizeUnchanged = pixelWidth > 0 && pixelHeight > 0 &&
                                  frame_.width() == static_cast<std::uint32_t>(pixelWidth) &&
                                  frame_.height() == static_cast<std::uint32_t>(pixelHeight);
  if (frameSizeUnchanged) {
    frame_.fill(tiny_skia::Color::transparent);
  } else {
    frame_ = createTransparentPixmap(pixelWidth, pixelHeight);
  }
  deviceFromLocalTransform_ = Transform2d();
  deviceFromLocalTransformStack_.clear();
  currentClipMask_.reset();
  clipStack_.clear();
  clipRestoreStack_.clear();
  reusableClipMasks_.clear();
  clipMaskAllocationRejected_ = false;
  surfaceStack_.clear();
  filterLayerStack_.clear();
  layerBackdropDepths_.clear();
  rejectedFilterDepth_ = 0;
  patternFillPaint_.reset();
  patternStrokePaint_.reset();
  spanPatternTiles_ = SpanPatternTiles();
  frameCounters_ = RendererTinySkiaFrameCounters();
  // INVARIANT: The memo of the checked registry lives for one frame only. It compares registry
  // addresses, which is safe only for that long. See `EnsureCacheInvalidationWired`.
  cacheWiringCheckedRegistry_ = nullptr;

  ++frameIndex_;
  retainedSpanStats_ = RetainedSpanStats();
  clipEpoch_ = 0;
  clipEpochStack_.clear();
  if (frame_.size() != previousFrameSize_) {
    // INVARIANT: The remembered clip masks have the size of the surface, so none of them can match
    // after a change of size. If they stayed, a viewport that changes its size would hold masks of
    // every size.
    clipEpochSlots_.clear();
    scratchPixmapPool_.clear();
    previousFrameSize_ = frame_.size();
  }
}

void RendererTinySkia::endFrame() {
  if (!surfaceStack_.empty() && verbose_) {
    std::cerr << "RendererTinySkia: unbalanced surface stack at endFrame\n";
  }
  if (skipsLaterDraws()) {
    // INVARIANT: The frame of an offscreen instance that lost a draw counts as refused. A filter
    // image outlives the frame that closed the limit.
    cssMaskWorkBudget_->recordRefusal();
  }

  surfaceStack_.clear();
  filterLayerStack_.clear();
  layerBackdropDepths_.clear();
  rejectedFilterDepth_ = 0;
  deviceFromLocalTransform_ = Transform2d();
  deviceFromLocalTransformStack_.clear();
  currentClipMask_.reset();
  clipStack_.clear();
  clipRestoreStack_.clear();
  reusableClipMasks_.clear();
  clipMaskAllocationRejected_ = false;
  cacheWiringCheckedRegistry_ = nullptr;
}

void RendererTinySkia::setTransform(const Transform2d& transform) {
  deviceFromLocalTransform_ = transform;
  Transform2d captureFromDevice;
  for (auto it = surfaceStack_.rbegin(); it != surfaceStack_.rend(); ++it) {
    if (it->kind == SurfaceKind::PatternTile) {
      deviceFromLocalTransform_ = scaleTransformOutput(
          transform,
          Vector2d(it->patternRasterFromTile.data[0], it->patternRasterFromTile.data[3]));
      break;
    }
    captureFromDevice = it->captureFromParent * captureFromDevice;
  }
  deviceFromLocalTransform_ = deviceFromLocalTransform_ * captureFromDevice;
}

void RendererTinySkia::pushTransform(const Transform2d& transform) {
  deviceFromLocalTransformStack_.push_back(deviceFromLocalTransform_);
  deviceFromLocalTransform_ = transform * deviceFromLocalTransform_;
}

void RendererTinySkia::popTransform() {
  if (deviceFromLocalTransformStack_.empty()) {
    return;
  }

  deviceFromLocalTransform_ = deviceFromLocalTransformStack_.back();
  deviceFromLocalTransformStack_.pop_back();
}

std::optional<Box2d> RendererTinySkia::limitToOuterClip(const ResolvedClip& clip,
                                                        tiny_skia::Mask& clipMask,
                                                        const Box2d& pixels) {
  std::optional<Box2d> deviceRect = RectangularClipInDevice(clip, deviceFromLocalTransform_);
  if (const auto& outer = clipStack_.back()) {
    if (deviceRect && outer->deviceRect) {
      deviceRect = IntersectClipRects(*deviceRect, *outer->deviceRect);
    } else {
      intersectMaskPixels(clipMask, outer->coverage, pixels);
      deviceRect.reset();
    }
  }
  if (deviceRect && ((clip.clipRect.has_value() && !clip.clipPaths.empty()) || clipStack_.back())) {
    ClearMaskPixels(clipMask, pixels);
    drawRectIntoMask(clipMask, *deviceRect, Transform2d(), antialias_, *polygonBudget_);
  }

  return deviceRect;
}

void RendererTinySkia::pushClip(const ResolvedClip& clip) {
  clipEpochStack_.push_back(clipEpoch_);
  if (clip.empty()) {
    clipStack_.emplace_back();
    clipRestoreStack_.push_back(false);
    return;
  }

  clipStack_.push_back(std::move(currentClipMask_));
  clipRestoreStack_.push_back(true);
  currentClipMask_.reset();

  if (rejectedFilterDepth_ != 0) {
    return;
  }

  std::optional<tiny_skia::Mask> clipMask = buildClipMask(clip);
  if (!clipMask.has_value()) {
    clipMaskAllocationRejected_ = true;
    cssMaskWorkBudget_->recordRefusal();
    return;
  }

  std::optional<Box2d> reusablePixels;
  if (clip.clipRect.has_value() && clip.clipPaths.empty()) {
    reusablePixels = MaskPixelsOfRect(*clipMask, *clip.clipRect, deviceFromLocalTransform_);
  }
  const Box2d pixels = reusablePixels.value_or(WholeMask(*clipMask));

  Box2d bounds = ClipBounds(clip, deviceFromLocalTransform_);
  if (const auto& outer = clipStack_.back()) {
    bounds = IntersectClipRects(bounds, outer->bounds);
  }
  const std::optional<Box2d> deviceRect = limitToOuterClip(clip, *clipMask, pixels);
  if (reusablePixels && deviceRect) {
    // INVARIANT: `popClip()` clears these pixels for the next clip, so they include every pixel
    // that `limitToOuterClip()` can draw. Its coordinates are not rounded in the same way as the
    // first.
    reusablePixels->addBox(MaskPixelsOfRect(*clipMask, *deviceRect, Transform2d()));
  }
  currentClipMask_ = ClipMask{std::move(*clipMask), deviceRect, bounds,
                              cssMaskWorkBudget_->refusals, reusablePixels};
  // INVARIANT: `clipEpochStack_` already holds the epoch that this clip replaced, so the clip's
  // depth is one less than the size of the stack.
  clipEpoch_ = assignClipEpoch(clipEpochStack_.size() - 1);
}

void RendererTinySkia::popClip() {
  if (clipStack_.empty()) {
    currentClipMask_.reset();
    clipEpoch_ = 0;
    return;
  }

  if (clipRestoreStack_.back()) {
    if (currentClipMask_.has_value()) {
      // INVARIANT: A refused clip inside this one leaves no current surface to test against, so its
      // loss always counts.
      const PaintLossScope losses(
          *cssMaskWorkBudget_,
          clipMaskAllocationRejected_ ||
              IsVisibleOnSurface(currentClipMask_->bounds, Transform2d(),
                                 Vector2d(currentPixmap().width(), currentPixmap().height())),
          currentClipMask_->refusalsBefore);
      if (currentClipMask_->reusablePixels) {
        ClearMaskPixels(currentClipMask_->coverage, *currentClipMask_->reusablePixels);
        reusableClipMasks_.push_back(std::move(currentClipMask_->coverage));
      }
    }
    currentClipMask_ = std::move(clipStack_.back());
  }
  clipStack_.pop_back();
  clipRestoreStack_.pop_back();
  clipEpoch_ = clipEpochStack_.back();
  clipEpochStack_.pop_back();
}

std::uint64_t RendererTinySkia::assignClipEpoch(std::size_t depth) {
  if (!retainedSpansEnabled_ || !currentClipMask_.has_value()) {
    return 0;
  }

  if (!clipEpochRetentionActive_ || !surfaceStack_.empty()) {
    return nextClipEpoch_++;
  }

  // Remembering one mask per depth is what makes the identity useful: a document's clip stack
  // is rebuilt in the same order every frame, so an unchanged clip meets its own previous mask
  // and keeps its identity, while any change takes a new one. Past the cap the identity is
  // fresh every time, so deeply clipped shapes rasterize rather than letting a document choose
  // how many full-surface masks this renderer holds.
  if (depth >= kMaxRetainedClipDepth) {
    return nextClipEpoch_++;
  }

  if (clipEpochSlots_.size() <= depth) {
    clipEpochSlots_.resize(depth + 1);
  }

  ClipEpochSlot& slot = clipEpochSlots_[depth];
  if (slot.epoch != 0 && slot.mask.has_value() &&
      SameClipRect(slot.mask->deviceRect, currentClipMask_->deviceRect) &&
      masksEqual(slot.mask->coverage, currentClipMask_->coverage)) {
    return slot.epoch;
  }

  slot.mask = currentClipMask_;
  slot.epoch = nextClipEpoch_++;
  return slot.epoch;
}

RendererTinySkia::RetainedTarget RendererTinySkia::retainedTargetFor(
    const EntityHandle& sourceEntity) {
  // Coverage is retained only for a draw that goes straight to the root surface: a layer,
  // mask, or pattern-tile surface is rebuilt with the thing that owns it, so a recording made
  // against one describes a surface that no longer exists. A draw with no source entity (a
  // replayed snapshot, an overlay, a test harness) has no identity to key on.
  if (!retainedSpansEnabled_ || !surfaceStack_.empty() || !sourceEntity) {
    return RetainedTarget();
  }

  Registry& registry = *sourceEntity.registry();
  EnsureRetainedSpanInvalidationWired(registry);

  RetainedSpanDocumentState& state = RetainedSpanStateFor(registry, retainedSpanBudgetBytes_);
  retainedSpanStats_.documentDisabled = state.disabled;
  retainedSpanStats_.evictions = state.evictions;
  if (state.disabled) {
    return RetainedTarget();
  }

  if (frameToken_ == 0 || frameTokenIndex_ != frameIndex_) {
    // Take this frame's identity from the document rather than from a renderer-local counter:
    // entries live on the document, so two renderers drawing it would otherwise agree on frame
    // numbers and each would look to the other like a second draw of the same shape.
    frameToken_ = ++state.frameCounter;
    frameTokenIndex_ = frameIndex_;
  }

  RetainedSpansComponent& entry = sourceEntity.get_or_emplace<RetainedSpansComponent>();
  if (entry.drawFrame != frameToken_) {
    entry.drawFrame = frameToken_;
    entry.drawsThisFrame = 0;
  }

  ++entry.drawsThisFrame;
  if (entry.drawsThisFrame > 1 && !entry.ambiguous) {
    // One entity, several draws in one frame: an instanced shape drawn through a shadow tree,
    // or a shape whose `paint-order` splits fill and stroke into separate draws. A single entry
    // can only describe one of them, and alternating between them would re-capture on every
    // draw, so this entity stops retaining.
    entry.ambiguous = true;
    state.liveBytes -= std::min(state.liveBytes, entry.chargedBytes);
    entry.chargedBytes = 0;
    entry.fill = RetainedSpanSlot();
    entry.stroke = RetainedSpanSlot();
  }

  if (entry.ambiguous) {
    return RetainedTarget();
  }

  entry.lastUsedFrame = frameToken_;
  return RetainedTarget{&entry, &state};
}

void RendererTinySkia::pushIsolatedLayer(double opacity, MixBlendMode blendMode) {
  layerBackdropDepths_.push_back(surfaceStack_.size());
  SurfaceFrame frame;
  frame.kind = SurfaceKind::IsolatedLayer;
  frame.refusalsBefore = cssMaskWorkBudget_->refusals;
  frame.opacity = opacity;
  frame.blendMode = blendMode;
  if (rejectedFilterDepth_ != 0) {
    frame.allocationRejected = true;
    surfaceStack_.push_back(std::move(frame));
    return;
  }
  const int width = static_cast<int>(currentPixmap().width());
  const int height = static_cast<int>(currentPixmap().height());
  if (!reserveSurfaces(width, height, /*surfaceCount=*/1u)) {
    surfaceStack_.push_back(std::move(frame));
    return;
  }
  frame.pixmap = acquireScratchPixmap(width, height);
  surfaceStack_.push_back(std::move(frame));
}

void RendererTinySkia::popIsolatedLayer() {
  if (!layerBackdropDepths_.empty()) {
    layerBackdropDepths_.pop_back();
  }
  if (surfaceStack_.empty() || surfaceStack_.back().kind != SurfaceKind::IsolatedLayer) {
    return;
  }

  SurfaceFrame frame = std::move(surfaceStack_.back());
  surfaceStack_.pop_back();
  const PaintLossScope losses(*cssMaskWorkBudget_, frame.opacity > 0.0, frame.refusalsBefore);
  if (frame.allocationRejected) {
    return;
  }
  compositePixmap(frame.pixmap, frame.opacity, frame.blendMode);
  releaseScratchPixmap(std::move(frame.pixmap));
}

#ifdef DONNER_FILTERS_ENABLED
components::FilterStandardInputUsage RendererTinySkia::filterCaptureInputs(
    const components::FilterGraph& graph) const {
  return components::StandardInputUsage(graph);
}

/// Execution and capture sizes for one candidate filter input layout.
struct TinySkiaFilterPlan {
  FilterInputBuffer buffer;               ///< Input raster layout.
  std::uint64_t executionPixelCount = 0;  ///< Pixels the graph executes over.
  std::uint64_t captureBytes = 0;         ///< Capture surface bytes.
  bool fullExecutionFits = false;         ///< Whether the whole raster fits execution limits.
  bool localRasterReserved =
      false;  ///< Whether the transformed path's local raster fits and is used.
};

/// Plan a filter layer over \p buffer without reserving anything, or `std::nullopt` when the
/// layout cannot execute within the surface and graph execution limits.
std::optional<TinySkiaFilterPlan> PlanTinySkiaFilter(const components::FilterGraph& filterGraph,
                                                     const std::optional<Box2d>& filterRegion,
                                                     const Transform2d& deviceFromFilter,
                                                     const FilterInputBuffer& buffer,
                                                     std::uint64_t surfaceCount) {
  if (buffer.width <= 0 || buffer.height <= 0) {
    return std::nullopt;
  }
  const std::uint64_t pixelCount =
      static_cast<std::uint64_t>(buffer.width) * static_cast<std::uint64_t>(buffer.height);
  if (pixelCount > components::kMaximumFilterSurfacePixels ||
      pixelCount > std::numeric_limits<std::uint64_t>::max() / 4u / surfaceCount) {
    return std::nullopt;
  }
  const bool fullExecutionFits = components::FilterGraphFitsExecutionBudget(
      filterGraph, pixelCount, components::FilterMemoryModel::CpuFloatNamedResults);
  const std::optional<std::uint64_t> localPixelCount =
      ComputeLocalFilterPixels(filterGraph, filterRegion, deviceFromFilter, fullExecutionFits);
  if (!fullExecutionFits && !localPixelCount.has_value()) {
    return std::nullopt;
  }
  TinySkiaFilterPlan plan{buffer, pixelCount, pixelCount * 4u * surfaceCount, fullExecutionFits,
                          localPixelCount.has_value()};
  if (localPixelCount.has_value()) {
    plan.executionPixelCount =
        fullExecutionFits ? std::max(pixelCount, *localPixelCount) : *localPixelCount;
    plan.captureBytes += *localPixelCount * 4u;
  }
  return plan;
}

/// The raster chosen for a filter layer, and what it counts for in the limits of the frame.
struct TinySkiaFilterCandidate {
  TinySkiaFilterPlan plan;             ///< Plan that runs.
  TinySkiaFilterPlan counted;          ///< Plan that is charged.
  std::optional<Box2d> countedPixels;  ///< See \ref FilterLayerLayout::countedPixels.
};

/// Prefers a raster over the part of the filter region the viewport can show, with the graph's
/// input margin, but never lets the margin turn an admissible filter into a frame-wide rejection:
/// falls back to the viewport layout when that raster is larger than the viewport and would not
/// fit. A CPU pixmap costs its pixels and is reused only at its exact size, so the layout keeps
/// tight 1-pixel granularity rather than padding small regions up to 64x64. Returns nothing when no
/// layout can execute. \p fits tells whether the frame has room for a plan.
template <typename Fits>
std::optional<TinySkiaFilterCandidate> ChooseTinySkiaFilterLayout(
    const components::FilterGraph& filterGraph, const std::optional<Box2d>& filterRegion,
    const Transform2d& deviceFromFilter, int viewportWidth, int viewportHeight,
    const std::optional<Box2d>& countedPixels, std::uint64_t surfaceCount, const Fits& fits) {
  const auto planFor = [&](const FilterInputBuffer& buffer) {
    return PlanTinySkiaFilter(filterGraph, filterRegion, deviceFromFilter, buffer, surfaceCount);
  };
  const auto pixels = [](const FilterInputBuffer& buffer) {
    return static_cast<std::uint64_t>(std::max(buffer.width, 0)) *
           static_cast<std::uint64_t>(std::max(buffer.height, 0));
  };
  const FilterLayerLayout layout = LayoutFilterLayer(
      filterGraph, filterRegion, deviceFromFilter, viewportWidth, viewportHeight, countedPixels,
      components::FilterMemoryModel::CpuFloatNamedResults, /*granularity=*/1);
  const FilterInputBuffer surface =
      CountedFilterSurface(countedPixels, viewportWidth, viewportHeight);
  std::optional<TinySkiaFilterPlan> counted = planFor(layout.counted);
  if (pixels(layout.counted) > pixels(surface) && !fits(counted)) {
    counted = planFor(surface);
  } else if (counted && layout.enlarged()) {
    // INVARIANT: A transformed blur also runs on a raster of its own, which is charged in full. So
    // such a filter keeps the counted raster.
    if (const std::optional<TinySkiaFilterPlan> enlarged = planFor(layout.raster);
        enlarged && enlarged->fullExecutionFits && !enlarged->localRasterReserved) {
      return TinySkiaFilterCandidate{*enlarged, *counted, layout.countedPixels()};
    }
  }
  if (!counted) {
    return std::nullopt;
  }
  return TinySkiaFilterCandidate{*counted, *counted, std::nullopt};
}

std::optional<Box2d> RendererTinySkia::countedTargetPixels() const {
  for (auto it = surfaceStack_.rbegin(); it != surfaceStack_.rend(); ++it) {
    if (it->kind == SurfaceKind::FilterLayer) {
      return it->countedPixels;
    }
    if (it->kind == SurfaceKind::PatternTile) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

std::optional<RendererTinySkia::FilterAdmission> RendererTinySkia::admitFilterLayer(
    const components::FilterGraph& filterGraph, const std::optional<Box2d>& filterRegion,
    const Transform2d& deviceFromFilter, int viewportWidth, int viewportHeight) {
  const components::FilterStandardInputUsage inputs = filterCaptureInputs(filterGraph);
  const bool usesFillPaint = inputs.fillPaint;
  const bool usesStrokePaint = inputs.strokePaint;
  const bool readsBackdrop = inputs.readsBackdrop();
  const std::uint64_t surfaceCount = 1u + static_cast<std::uint64_t>(usesFillPaint) +
                                     static_cast<std::uint64_t>(usesStrokePaint) +
                                     static_cast<std::uint64_t>(readsBackdrop);

  const auto fits = [&](const std::optional<TinySkiaFilterPlan>& candidate) {
    return candidate.has_value() &&
           filterExecutionBudget_->canReserve(filterGraph, candidate->executionPixelCount,
                                              components::FilterMemoryModel::CpuFloatNamedResults,
                                              candidate->captureBytes);
  };
  const std::optional<TinySkiaFilterCandidate> candidate =
      ChooseTinySkiaFilterLayout(filterGraph, filterRegion, deviceFromFilter, viewportWidth,
                                 viewportHeight, countedTargetPixels(), surfaceCount, fits);
  if (!candidate.has_value()) {
    filterExecutionBudget_->refuseOversizedGraph();
    return std::nullopt;
  }

  // INVARIANT: Only the counted raster is charged, so this filter and every later one have at least
  // as much room as without content outside the surface.
  auto reservation = filterExecutionBudget_->reserve(
      filterGraph, candidate->counted.executionPixelCount,
      components::FilterMemoryModel::CpuFloatNamedResults, candidate->counted.captureBytes);
  if (!reservation.has_value()) {
    return std::nullopt;
  }
  if (candidate->countedPixels) {
    surfaceBudget_->allowFilterMargins(/*bytesPerPixel=*/4);
  }
  const TinySkiaFilterPlan* plan = &candidate->plan;
  return FilterAdmission{plan->buffer.width,
                         plan->buffer.height,
                         plan->buffer.offsetX,
                         plan->buffer.offsetY,
                         usesFillPaint,
                         usesStrokePaint,
                         readsBackdrop,
                         !plan->fullExecutionFits,
                         plan->localRasterReserved,
                         *reservation,
                         candidate->countedPixels};
}

bool RendererTinySkia::initializeFilterSurface(SurfaceFrame& frame,
                                               const FilterAdmission& admission) {
  frame.pixmap = acquireScratchPixmap(admission.width, admission.height);
  if (admission.usesFillPaint) {
    frame.fillPaintPixmap = acquireScratchPixmap(admission.width, admission.height);
  }
  if (admission.usesStrokePaint) {
    frame.strokePaintPixmap = acquireScratchPixmap(admission.width, admission.height);
  }
  const bool allocationFailed = frame.pixmap.width() == 0 || frame.pixmap.height() == 0 ||
                                (admission.usesFillPaint && !frame.fillPaintPixmap.has_value()) ||
                                (admission.usesStrokePaint && !frame.strokePaintPixmap.has_value());
  if (!allocationFailed) {
    return true;
  }
  filterExecutionBudget_->release(frame.filterReservation);
  filterExecutionBudget_->reject();
  return false;
}
#endif  // DONNER_FILTERS_ENABLED

namespace {

/// Copies \p source into \p destination so that destination pixel (x, y) is source pixel
/// (x - offset.x, y - offset.y), in whole rows; pixels outside \p source keep their contents.
void CopyPixmapAtOffset(const tiny_skia::Pixmap& source, tiny_skia::Pixmap& destination,
                        Vector2i offset) {
  const int width = static_cast<int>(destination.width());
  const int xBegin = std::max(0, offset.x);
  const int xEnd = std::min(width, static_cast<int>(source.width()) + offset.x);
  const int yEnd = std::min(static_cast<int>(destination.height()),
                            static_cast<int>(source.height()) + offset.y);
  const auto from = source.data();
  auto to = destination.data();
  for (int y = std::max(0, offset.y); y < yEnd && xBegin < xEnd; ++y) {
    const auto sourceOffset =
        (static_cast<std::size_t>(y - offset.y) * source.width() + (xBegin - offset.x)) * 4u;
    const auto destinationOffset = (static_cast<std::size_t>(y) * width + xBegin) * 4u;
    std::memcpy(&to[destinationOffset], &from[sourceOffset],
                static_cast<std::size_t>(xEnd - xBegin) * 4u);
  }
}

}  // namespace

tiny_skia::Pixmap RendererTinySkia::captureFilterBackdrop(
    const components::FilterGraph& filterGraph, const FilterAdmission& admission) const {
  tiny_skia::Pixmap backdrop = createTransparentPixmap(admission.width, admission.height);
  // Skip the filtered element's own layers: its opacity group, masks and outer filter stages.
  // Records never name a depth above the current stack; the clamp keeps an unbalanced caller
  // of the push/pop API from indexing past it.
  const std::size_t skip =
      std::min<std::size_t>(filterGraph.backdropLayerSkip, layerBackdropDepths_.size());
  const std::size_t depth = std::min(
      surfaceStack_.size(),
      skip == 0 ? surfaceStack_.size() : layerBackdropDepths_[layerBackdropDepths_.size() - skip]);
  const tiny_skia::Pixmap& source = depth == 0 ? frame_ : surfaceStack_[depth - 1].pixmap;
  // Each filter layer above the backdrop moved its contents by its input margin; this layer's own
  // margin moves them once more.
  Vector2i offset(admission.bufferOffsetX, admission.bufferOffsetY);
  for (std::size_t index = depth; index < surfaceStack_.size(); ++index) {
    if (surfaceStack_[index].kind == SurfaceKind::FilterLayer) {
      offset += Vector2i(surfaceStack_[index].filterBufferOffsetX,
                         surfaceStack_[index].filterBufferOffsetY);
    }
  }
  CopyPixmapAtOffset(source, backdrop, offset);
  return backdrop;
}

void RendererTinySkia::pushFilterLayer(const components::FilterGraph& filterGraph,
                                       const std::optional<Box2d>& filterRegion) {
#ifdef DONNER_FILTERS_ENABLED
  // INVARIANT: Taken before the frame of this layer exists, so that it names the target that the
  // layer composites onto.
  const std::size_t backdropDepthBeforePush = surfaceStack_.size();
  layerBackdropDepths_.push_back(backdropDepthBeforePush);
  if (rejectedFilterDepth_ != 0) {
    filterLayerStack_.push_back(false);
    ++rejectedFilterDepth_;
    return;
  }

  SurfaceFrame frame;
  frame.kind = SurfaceKind::FilterLayer;
  frame.filterGraph = filterGraph;
  frame.filterRegion = filterRegion;
  frame.deviceFromFilter = deviceFromLocalTransform_;

  const int viewportWidth = static_cast<int>(currentPixmap().width());
  const int viewportHeight = static_cast<int>(currentPixmap().height());
  std::optional<FilterAdmission> admission = admitFilterLayer(
      filterGraph, filterRegion, frame.deviceFromFilter, viewportWidth, viewportHeight);
  if (!admission.has_value()) {
    cssMaskWorkBudget_->recordRefusal();
    filterLayerStack_.push_back(false);
    ++rejectedFilterDepth_;
    return;
  }
  frame.filterReservation = admission->reservation;
  frame.localRasterRequiredForBudget = admission->localRasterRequired;
  frame.localRasterReserved = admission->localRasterReserved;
  frame.captureFromParent =
      Transform2d::Translate(admission->bufferOffsetX, admission->bufferOffsetY);
  if (frame.localRasterReserved &&
      CanCaptureFilterSourceLocally(filterGraph, frame.deviceFromFilter)) {
    const auto geometry = ComputeLocalFilterRasterGeometry(
        filterGraph, filterRegion, frame.deviceFromFilter, !frame.localRasterRequiredForBudget);
    if (geometry) {
      frame.capturedLocally = true;
      frame.captureFromParent =
          FilterRasterFromDevice(frame.deviceFromFilter, geometry->paddedRegion.topLeft,
                                 Vector2d(geometry->scaleX, geometry->scaleY));
      admission->width = geometry->width;
      admission->height = geometry->height;
      admission->bufferOffsetX = 0;
      admission->bufferOffsetY = 0;
    }
  }
  frame.countedPixels = admission->countedPixels;
  frame.filterBufferOffsetX = admission->bufferOffsetX;
  frame.filterBufferOffsetY = admission->bufferOffsetY;
  filterLayerStack_.push_back(true);
  if (!initializeFilterSurface(frame, *admission)) {
    filterLayerStack_.back() = false;
    ++rejectedFilterDepth_;
    return;
  }
  populateFilterPaintInputs(frame, *admission);
  if (admission->readsBackdrop) {
    // INVARIANT: Copy the backdrop before the frame is on the stack, so that it has only the
    // targets below this layer.
    layerBackdropDepths_.pop_back();
    frame.backdropPixmap = captureFilterBackdrop(filterGraph, *admission);
    layerBackdropDepths_.push_back(backdropDepthBeforePush);
  }

  // SPEC: Filter Effects 1, section 2 (Module interactions): the filter comes before clipping,
  // masking and opacity, so the content is captured without the clip.
  frame.savedClipMask = std::move(currentClipMask_);
  frame.savedClipStack = std::move(clipStack_);
  frame.savedClipRestoreStack = std::move(clipRestoreStack_);
  frame.savedClipEpoch = clipEpoch_;
  frame.savedClipEpochStack = std::move(clipEpochStack_);
  currentClipMask_.reset();
  clipStack_.clear();
  clipRestoreStack_.clear();
  clipEpoch_ = 0;
  clipEpochStack_.clear();

  surfaceStack_.push_back(std::move(frame));

  // INVARIANT: setTransform ran before this capture opened, so the capture transform is added here.
  // Later calls include it.
  const auto& pushedFrame = surfaceStack_.back();
  deviceFromLocalTransform_ = deviceFromLocalTransform_ * pushedFrame.captureFromParent;
#else
  (void)filterGraph;
  (void)filterRegion;
#endif
}

bool RendererTinySkia::supportsFilterLayers() const {
#ifdef DONNER_FILTERS_ENABLED
  return true;
#else
  return false;
#endif
}

#ifdef DONNER_FILTERS_ENABLED
bool RendererTinySkia::assembleTransformedShadow(
    SurfaceFrame& frame, tiny_skia::Pixmap& localPixmap, const TransformedShadowGraphs& graphs,
    const Transform2d& localFromFilter, const Box2d& localFilterRegion, const Vector2d& paddedSize,
    const Transform2d& deviceFromLocal) {
  constexpr auto kMemory = components::FilterMemoryModel::CpuFloatNamedResults;
  const uint64_t devicePixels = uint64_t{frame.pixmap.width()} * frame.pixmap.height();
  const uint64_t localPixels = uint64_t{localPixmap.width()} * localPixmap.height();
  auto budget = *filterExecutionBudget_;
  auto shadow = budget.reserve(graphs.shadow, localPixels, kMemory, devicePixels * 4);
  auto merge = budget.reserve(graphs.merge, devicePixels, kMemory, 0);
  if (!shadow || !merge) {
    return false;
  }
  tiny_skia::Pixmap deviceShadow = createTransparentPixmap(static_cast<int>(frame.pixmap.width()),
                                                           static_cast<int>(frame.pixmap.height()));
  if (deviceShadow.width() == 0 || deviceShadow.height() == 0) {
    return false;
  }
  *filterExecutionBudget_ = budget;
  const Transform2d bufferFromDevice =
      Transform2d::Translate(frame.filterBufferOffsetX, frame.filterBufferOffsetY);
  const Transform2d bufferFromFilter = frame.deviceFromFilter * bufferFromDevice;
  const bool shadowReady = ApplyTransformedShadowToPixmap(localPixmap, graphs, localFromFilter,
                                                          localFilterRegion, paddedSize);
  bool merged = false;
  if (shadowReady) {
    auto paint = makePixmapPaint(deviceShadow, tiny_skia::FilterQuality::Bilinear);
    paint.blendMode = tiny_skia::BlendMode::Source;
    auto output = deviceShadow.mutableView(polygonBudget_.get());
    tiny_skia::Painter::drawPixmap(output, 0, 0, localPixmap.view(), paint,
                                   toTinyTransform(deviceFromLocal * bufferFromDevice));
    merged =
        ApplyFilterGraphToPixmap(frame.pixmap, graphs.merge, bufferFromFilter, frame.filterRegion,
                                 true, nullptr, nullptr, nullptr, &deviceShadow);
  }
  filterExecutionBudget_->release(*merge);
  filterExecutionBudget_->release(*shadow);
  if (merged) {
    ClipFilterOutputToRegion(frame.pixmap, frame.filterRegion, bufferFromFilter);
  }
  return merged;
}

bool RendererTinySkia::filterLocalCapture(const SurfaceFrame& frame, tiny_skia::Pixmap& localPixmap,
                                          const Transform2d& localFromFilter,
                                          const Box2d& localFilterRegion) {
  // SourceGraphic is cropped before the blur reads from the padded local raster.
  const bool filtered = ApplyFilterGraphToPixmap(
      localPixmap, frame.filterGraph, localFromFilter, localFilterRegion,
      /*clipSourceToFilterRegion=*/true,
      frame.fillPaintPixmap.has_value() ? &*frame.fillPaintPixmap : nullptr,
      frame.strokePaintPixmap.has_value() ? &*frame.strokePaintPixmap : nullptr);
  if (!filtered && frame.capturedLocally) {
    // A direct capture has no device raster to fall back to.
    return false;
  }
  ClipFilterOutputToRegion(localPixmap, localFilterRegion, localFromFilter);
  return true;
}

namespace {

bool CanUseTransformedFilter(bool localRasterReserved, bool capturedLocally, bool hasFillPaint,
                             bool hasStrokePaint) {
  return localRasterReserved && (capturedLocally || (!hasFillPaint && !hasStrokePaint));
}

}  // namespace

bool RendererTinySkia::compositeTransformedFilter(SurfaceFrame& frame) {
  // INVARIANT: The local raster is used only if the admission has reserved it. Otherwise the filter
  // runs on the device raster that was reserved.
  if (!CanUseTransformedFilter(frame.localRasterReserved, frame.capturedLocally,
                               frame.fillPaintPixmap.has_value(),
                               frame.strokePaintPixmap.has_value())) {
    return false;
  }
  const std::optional<LocalFilterRasterGeometry> geometry =
      ComputeLocalFilterRasterGeometry(frame.filterGraph, frame.filterRegion,
                                       frame.deviceFromFilter, !frame.localRasterRequiredForBudget);
  if (!geometry.has_value()) {
    return false;
  }

  tiny_skia::Pixmap localPixmap;
  if (frame.capturedLocally) {
    localPixmap = std::move(frame.pixmap);
  } else {
    if (std::exchange(failNextLocalFilterRasterAllocationForTesting_, false)) {
      return false;
    }
    localPixmap = createTransparentPixmap(geometry->width, geometry->height);
    if (localPixmap.width() == 0 || localPixmap.height() == 0) {
      return false;
    }
    const Transform2d localFromDevice =
        FilterRasterFromDevice(frame.deviceFromFilter, geometry->paddedRegion.topLeft,
                               Vector2d(geometry->scaleX, geometry->scaleY));
    tiny_skia::PixmapPaint resamplePaint =
        makePixmapPaint(localPixmap, tiny_skia::FilterQuality::Bilinear);
    resamplePaint.opacity = 1.0f;
    resamplePaint.blendMode = tiny_skia::BlendMode::Source;
    auto localView = localPixmap.mutableView(polygonBudget_.get());
    // INVARIANT: The pixel (0, 0) of the capture is device (-offsetX, -offsetY) if the input buffer
    // extends past the top left corner of the viewport.
    const Transform2d localFromBuffer =
        Transform2d::Translate(-frame.filterBufferOffsetX, -frame.filterBufferOffsetY) *
        localFromDevice;
    tiny_skia::Painter::drawPixmap(localView, 0, 0, frame.pixmap.view(), resamplePaint,
                                   toTinyTransform(localFromBuffer));
  }

  const Transform2d localFromFilter = Transform2d::Scale(geometry->scaleX, geometry->scaleY);
  const Box2d localFilterRegion(Vector2d(geometry->blurPadding, geometry->blurPadding),
                                Vector2d(geometry->blurPadding + frame.filterRegion->width(),
                                         geometry->blurPadding + frame.filterRegion->height()));
  const Transform2d deviceFromLocal =
      Transform2d::Scale(1.0 / geometry->scaleX, 1.0 / geometry->scaleY) *
      Transform2d::Translate(geometry->paddedRegion.topLeft.x, geometry->paddedRegion.topLeft.y) *
      frame.deviceFromFilter;
  if (const auto foreground = ApplicableTransformedShadow(frame.filterGraph, frame.deviceFromFilter,
                                                          !frame.localRasterRequiredForBudget)) {
    if (!assembleTransformedShadow(
            frame, localPixmap, SplitTransformedShadow(frame.filterGraph, *foreground),
            localFromFilter, localFilterRegion, geometry->paddedRegion.size(), deviceFromLocal)) {
      return false;
    }
    drawFilterCapture(frame);
    return true;
  }
  if (!filterLocalCapture(frame, localPixmap, localFromFilter, localFilterRegion)) {
    return false;
  }

  tiny_skia::PixmapPaint compositePaint =
      makePixmapPaint(currentPixmap(), tiny_skia::FilterQuality::Bilinear);
  compositePaint.opacity = 1.0f;
  compositePaint.blendMode = tiny_skia::BlendMode::SourceOver;
  const tiny_skia::Mask* mask = currentClipCoverage();
  auto pixmapView = currentPixmapView();
  tiny_skia::Painter::drawPixmap(pixmapView, 0, 0, localPixmap.view(), compositePaint,
                                 toTinyTransform(deviceFromLocal), mask);
  return true;
}

tiny_skia::Pixmap RendererTinySkia::extractFilterViewport(const SurfaceFrame& frame, int width,
                                                          int height) {
  tiny_skia::Pixmap viewport = createTransparentPixmap(width, height);
  const auto source = frame.pixmap.data();
  auto destination = viewport.data();
  const int sourceWidth = static_cast<int>(frame.pixmap.width());
  const int sourceHeight = static_cast<int>(frame.pixmap.height());
  for (int y = 0; y < height; ++y) {
    const int sourceY = y + frame.filterBufferOffsetY;
    if (sourceY < 0 || sourceY >= sourceHeight) {
      continue;
    }
    const int sourceXStart = std::max(0, frame.filterBufferOffsetX);
    const int sourceXEnd = std::min(sourceWidth, frame.filterBufferOffsetX + width);
    if (sourceXStart >= sourceXEnd) {
      continue;
    }
    const int destinationX = sourceXStart - frame.filterBufferOffsetX;
    const auto sourceOffset = static_cast<std::size_t>((sourceY * sourceWidth + sourceXStart) * 4);
    const auto destinationOffset = static_cast<std::size_t>((y * width + destinationX) * 4);
    const auto count = static_cast<std::size_t>((sourceXEnd - sourceXStart) * 4);
    std::memcpy(&destination[destinationOffset], &source[sourceOffset], count);
  }
  return viewport;
}

void RendererTinySkia::compositeDeviceFilter(SurfaceFrame& frame) {
  const bool hasOffset = frame.filterBufferOffsetX != 0 || frame.filterBufferOffsetY != 0;
  const Transform2d bufferDeviceFromFilter =
      hasOffset ? frame.deviceFromFilter *
                      Transform2d::Translate(frame.filterBufferOffsetX, frame.filterBufferOffsetY)
                : frame.deviceFromFilter;
  ApplyFilterGraphToPixmap(
      frame.pixmap, frame.filterGraph, bufferDeviceFromFilter, frame.filterRegion, true,
      frame.fillPaintPixmap.has_value() ? &*frame.fillPaintPixmap : nullptr,
      frame.strokePaintPixmap.has_value() ? &*frame.strokePaintPixmap : nullptr, nullptr,
      frame.backdropPixmap.has_value() ? &*frame.backdropPixmap : nullptr);
  ClipFilterOutputToRegion(frame.pixmap, frame.filterRegion, bufferDeviceFromFilter);

  drawFilterCapture(frame);
}

void RendererTinySkia::drawFilterCapture(const SurfaceFrame& frame) {
  auto pixmapView = currentPixmapView();
  const bool exceedsTarget = FilterInputBuffer{static_cast<int>(frame.pixmap.width()),
                                               static_cast<int>(frame.pixmap.height()),
                                               frame.filterBufferOffsetX, frame.filterBufferOffsetY}
                                 .exceedsViewport(static_cast<int>(pixmapView.width()),
                                                  static_cast<int>(pixmapView.height()));
  tiny_skia::PixmapPaint paint =
      makePixmapPaint(currentPixmap(), tiny_skia::FilterQuality::Nearest);
  paint.opacity = 1.0f;
  paint.blendMode = tiny_skia::BlendMode::SourceOver;
  const tiny_skia::Mask* mask = currentClipCoverage();
  if (exceedsTarget) {
    tiny_skia::Pixmap viewport = extractFilterViewport(frame, static_cast<int>(pixmapView.width()),
                                                       static_cast<int>(pixmapView.height()));
    tiny_skia::Painter::drawPixmap(pixmapView, 0, 0, viewport.view(), paint,
                                   tiny_skia::Transform::identity(), mask);
    return;
  }
  tiny_skia::Painter::drawPixmap(pixmapView, 0, 0, frame.pixmap.view(), paint,
                                 tiny_skia::Transform::identity(), mask);
}
namespace {

std::optional<Box2d> ResolveFilterPaintRegion(const std::optional<Box2d>& filterRegion,
                                              const Transform2d& captureFromLocal, int width,
                                              int height) {
  if (filterRegion.has_value()) {
    return filterRegion;
  }
  if (NearZero(captureFromLocal.determinant())) {
    return std::nullopt;
  }
  const Box2d captureBounds(Vector2d::Zero(), Vector2d(width, height));
  return captureFromLocal.inverse().transformBox(captureBounds);
}

/// Whether a filter uses a fill or a stroke that can leave a mark.
bool UsesVisiblePaint(bool usesFill, bool fillLeavesMark, bool usesStroke, bool strokeLeavesMark) {
  return (usesFill && fillLeavesMark) || (usesStroke && strokeLeavesMark);
}

}  // namespace

void RendererTinySkia::populateFilterPaintInputs(SurfaceFrame& frame,
                                                 const FilterAdmission& admission) {
  if (!admission.usesFillPaint && !admission.usesStrokePaint) {
    return;
  }
  const bool fillLeavesMark = CanLeaveMark(paint_.fill, paint_.currentColor, paint_.fillOpacity);
  const bool strokeLeavesMark =
      CanLeaveMark(paint_.stroke, paint_.currentColor, paint_.strokeOpacity);
  const PaintLossScope losses(*cssMaskWorkBudget_,
                              UsesVisiblePaint(admission.usesFillPaint, fillLeavesMark,
                                               admission.usesStrokePaint, strokeLeavesMark));
  const Transform2d captureFromLocal = frame.deviceFromFilter * frame.captureFromParent;
  const std::optional<Box2d> paintRegion = ResolveFilterPaintRegion(
      frame.filterRegion, captureFromLocal, admission.width, admission.height);
  if (!paintRegion.has_value()) {
    return;
  }
  const std::optional<tiny_skia::Rect> tinyRegion =
      ToDrawnRect(*paintRegion, /*outset=*/0.0, captureFromLocal,
                  tiny_skia::IntSize(static_cast<std::uint32_t>(admission.width),
                                     static_cast<std::uint32_t>(admission.height)),
                  polygonBudget_.get());
  if (!tinyRegion.has_value()) {
    return;
  }
  const Box2d objectBounds = frame.filterGraph.paintBoundingBox.value_or(
      frame.filterGraph.elementBoundingBox.value_or(Box2d()));
  const tiny_skia::Transform transform = toTinyTransform(captureFromLocal);
  if (admission.usesFillPaint && frame.fillPaintPixmap.has_value()) {
    const PaintLossScope fillLosses(*cssMaskWorkBudget_, fillLeavesMark);
    if (std::optional<tiny_skia::Paint> fillPaint = makeFillPaint(objectBounds, std::nullopt)) {
      auto fillView = frame.fillPaintPixmap->mutableView(polygonBudget_.get());
      tiny_skia::Painter::fillRect(fillView, *tinyRegion, *fillPaint, transform, nullptr);
    }
  }
  if (admission.usesStrokePaint && frame.strokePaintPixmap.has_value()) {
    const PaintLossScope strokeLosses(*cssMaskWorkBudget_, strokeLeavesMark);
    StrokeParams paintStroke;
    paintStroke.strokeWidth = 1.0;
    if (std::optional<tiny_skia::Paint> strokePaint =
            makeStrokePaint(objectBounds, paintStroke, std::nullopt)) {
      auto strokeView = frame.strokePaintPixmap->mutableView(polygonBudget_.get());
      tiny_skia::Painter::fillRect(strokeView, *tinyRegion, *strokePaint, transform, nullptr);
    }
  }
}

#endif  // DONNER_FILTERS_ENABLED

#ifdef DONNER_FILTERS_ENABLED
namespace {

bool RejectFilterLayerIfLocalRasterRequired(
    bool localRasterRequiredForBudget, bool capturedLocally,
    components::FilterExecutionBudget::Reservation& reservation,
    components::FilterExecutionBudget& filterBudget, RendererCssMaskWorkBudget& maskBudget) {
  if (!localRasterRequiredForBudget && !capturedLocally) {
    return false;
  }
  // INVARIANT: There is no device capture to fall back to if the filter needed or captured a
  // local raster.
  filterBudget.reject();
  maskBudget.recordRefusal();
  filterBudget.release(reservation);
  return true;
}

bool ShouldRestoreFilterCaptureTransform(bool capturedLocally, int offsetX, int offsetY) {
  return capturedLocally || offsetX != 0 || offsetY != 0;
}

}  // namespace
#endif  // DONNER_FILTERS_ENABLED

void RendererTinySkia::popFilterLayer() {
#ifdef DONNER_FILTERS_ENABLED
  if (!layerBackdropDepths_.empty()) {
    layerBackdropDepths_.pop_back();
  }
  if (filterLayerStack_.empty()) {
    return;
  }
  const bool layerAccepted = filterLayerStack_.back();
  filterLayerStack_.pop_back();
  if (!layerAccepted) {
    rejectedFilterDepth_ -= static_cast<std::size_t>(rejectedFilterDepth_ != 0);
    return;
  }
  if (surfaceStack_.empty() || surfaceStack_.back().kind != SurfaceKind::FilterLayer) {
    return;
  }

  SurfaceFrame frame = std::move(surfaceStack_.back());
  surfaceStack_.pop_back();

  // INVARIANT: Restore the clip before the output of the filter is composited, because it applies
  // to the output.
  currentClipMask_ = std::move(frame.savedClipMask);
  clipStack_ = std::move(frame.savedClipStack);
  clipRestoreStack_ = std::move(frame.savedClipRestoreStack);
  clipEpoch_ = frame.savedClipEpoch;
  clipEpochStack_ = std::move(frame.savedClipEpochStack);

  if (ShouldRestoreFilterCaptureTransform(frame.capturedLocally, frame.filterBufferOffsetX,
                                          frame.filterBufferOffsetY)) {
    deviceFromLocalTransform_ = deviceFromLocalTransform_ * frame.captureFromParent.inverse();
  }

  if (compositeTransformedFilter(frame)) {
    releaseFramePixmaps(frame);
    filterExecutionBudget_->release(frame.filterReservation);
    return;
  }
  if (RejectFilterLayerIfLocalRasterRequired(frame.localRasterRequiredForBudget,
                                             frame.capturedLocally, frame.filterReservation,
                                             *filterExecutionBudget_, *cssMaskWorkBudget_)) {
    releaseFramePixmaps(frame);
    return;
  }
  compositeDeviceFilter(frame);
  releaseFramePixmaps(frame);
  filterExecutionBudget_->release(frame.filterReservation);
#endif  // DONNER_FILTERS_ENABLED
}

void RendererTinySkia::pushMask(const std::optional<Box2d>& maskBounds, MaskType maskType) {
  pushMask(maskBounds, maskType, ColorInterpolation::SRGB);
}

void RendererTinySkia::pushMask(const std::optional<Box2d>& maskBounds, MaskType maskType,
                                ColorInterpolation colorInterpolation) {
  layerBackdropDepths_.push_back(surfaceStack_.size());
  SurfaceFrame frame;
  frame.kind = SurfaceKind::MaskCapture;
  frame.maskBounds = maskBounds;
  frame.maskBoundsTransform = deviceFromLocalTransform_;
  frame.maskType = maskType;
  frame.maskColorInterpolation = colorInterpolation;
  frame.refusalsBefore = cssMaskWorkBudget_->refusals;
  if (rejectedFilterDepth_ != 0) {
    frame.allocationRejected = true;
    surfaceStack_.push_back(std::move(frame));
    return;
  }
  const int width = static_cast<int>(currentPixmap().width());
  const int height = static_cast<int>(currentPixmap().height());
  const std::size_t surfaceCount = 2u + (maskBounds.has_value() ? 1u : 0u);
  if (!reserveSurfaces(width, height, surfaceCount)) {
    frame.allocationRejected = true;
    surfaceStack_.push_back(std::move(frame));
    return;
  }
  frame.pixmap = acquireScratchPixmap(width, height);
  // INVARIANT: The clip of the parent applies to the masked result, not to the mask and the
  // content.
  frame.savedClipMask = std::move(currentClipMask_);
  frame.savedClipStack = std::move(clipStack_);
  frame.savedClipRestoreStack = std::move(clipRestoreStack_);
  frame.savedClipEpoch = clipEpoch_;
  frame.savedClipEpochStack = std::move(clipEpochStack_);
  currentClipMask_.reset();
  clipStack_.clear();
  clipRestoreStack_.clear();
  clipEpoch_ = 0;
  clipEpochStack_.clear();
  surfaceStack_.push_back(std::move(frame));
}

void RendererTinySkia::transitionMaskToContent() {
  if (surfaceStack_.empty() || surfaceStack_.back().kind != SurfaceKind::MaskCapture) {
    return;
  }

  SurfaceFrame& frame = surfaceStack_.back();
  if (frame.allocationRejected) {
    frame.kind = SurfaceKind::MaskContent;
    return;
  }
  if (lostMaskCoverage(frame.refusalsBefore)) {
    frame.pixmap.fill(tiny_skia::Color::transparent);
    frame.maskAlpha = MakeMaskCoverage(frame.pixmap, frame.maskType, frame.maskColorInterpolation);
  } else {
    frame.maskAlpha = MakeMaskCoverage(frame.pixmap, frame.maskType, frame.maskColorInterpolation);
    // INVARIANT: Reuse the mask surface in place for content rendering after extracting coverage.
    frame.pixmap.fill(tiny_skia::Color::transparent);
  }

  frame.kind = SurfaceKind::MaskContent;
}

void RendererTinySkia::restoreMaskClipAndApplyCoverage(SurfaceFrame& frame) {
  currentClipMask_ = std::move(frame.savedClipMask);
  clipStack_ = std::move(frame.savedClipStack);
  clipRestoreStack_ = std::move(frame.savedClipRestoreStack);
  clipEpoch_ = frame.savedClipEpoch;
  clipEpochStack_ = std::move(frame.savedClipEpochStack);

  std::optional<tiny_skia::Mask> combinedClip;
  const tiny_skia::Mask* clipCoverage = currentClipCoverage();
  if (frame.maskAlpha.has_value() && frame.maskBounds.has_value()) {
    combinedClip = createMaskForSize(frame.pixmap.width(), frame.pixmap.height());
    if (combinedClip.has_value()) {
      drawRectIntoMask(*combinedClip, *frame.maskBounds, frame.maskBoundsTransform, antialias_,
                       *polygonBudget_);
      clipCoverage = mergeMaskBoundsWithOuterClip(*frame.maskAlpha, *combinedClip, clipCoverage);
    }
  }
  if (!frame.maskAlpha.has_value() && clipCoverage == nullptr) {
    return;
  }
  auto pixmapView = frame.pixmap.mutableView();
  // Apply mask alpha and geometric clip separately so mask alpha multiplies clip coverage.
  if (frame.maskAlpha.has_value()) {
    tiny_skia::Painter::applyMask(pixmapView, *frame.maskAlpha);
  }
  if (clipCoverage != nullptr) {
    tiny_skia::Painter::applyMask(pixmapView, *clipCoverage);
  }
}

void RendererTinySkia::popMask() {
  if (!layerBackdropDepths_.empty()) {
    layerBackdropDepths_.pop_back();
  }
  if (surfaceStack_.empty() || surfaceStack_.back().kind != SurfaceKind::MaskContent) {
    return;
  }

  SurfaceFrame frame = std::move(surfaceStack_.back());
  surfaceStack_.pop_back();
  if (frame.allocationRejected) {
    return;
  }
  restoreMaskClipAndApplyCoverage(frame);
  compositePixmap(frame.pixmap, 1.0);
  releaseScratchPixmap(std::move(frame.pixmap));
}

bool RendererTinySkia::skipsLaterDraws() const {
  return drawBudget_->rejected() || textMaterializationBudget_->rejected() ||
         clipMaskAllocationRejected_;
}

bool RendererTinySkia::lostMaskCoverage(std::uint64_t refusalsBefore) const {
  return cssMaskWorkBudget_->refusals != refusalsBefore || skipsLaterDraws();
}

bool RendererTinySkia::reserveSurfaces(int width, int height, std::size_t surfaceCount) {
  if (surfaceBudget_->reserve(width, height, surfaceCount)) {
    return true;
  }
  cssMaskWorkBudget_->recordRefusal();
  return false;
}

namespace {

float CompositeMaskChannelAlpha(float sa, float da, MaskComposite mode) {
  switch (mode) {
    case MaskComposite::Add: return std::clamp(sa + da * (1.0f - sa), 0.0f, 1.0f);
    case MaskComposite::Subtract: return std::clamp(sa * (1.0f - da), 0.0f, 1.0f);
    case MaskComposite::Intersect: return std::clamp(sa * da, 0.0f, 1.0f);
    case MaskComposite::Exclude: return std::clamp(sa * (1.0f - da) + da * (1.0f - sa), 0.0f, 1.0f);
  }
  return sa;
}

}  // namespace

void RendererTinySkia::pushMaskCompositeLayer(MaskComposite mode) {
  layerBackdropDepths_.push_back(surfaceStack_.size());
  SurfaceFrame frame;
  frame.kind = SurfaceKind::MaskCompositeLayer;
  frame.maskCompositeMode = mode;
  frame.refusalsBefore = cssMaskWorkBudget_->refusals;
  frame.clipDepth = clipStack_.size();
  const int width = static_cast<int>(currentPixmap().width());
  const int height = static_cast<int>(currentPixmap().height());
  if (!clipStack_.empty()) {
    // INVARIANT: No clip is active when a layer opens. An operator replaces the whole mask, and a
    // clip around it could leave coverage that reveals content the operator hides.
    cssMaskWorkBudget_->recordRefusal();
  } else if (rejectedFilterDepth_ == 0 && reserveSurfaces(width, height)) {
    frame.pixmap = acquireScratchPixmap(width, height);
  }
  surfaceStack_.push_back(std::move(frame));
}

void RendererTinySkia::popMaskCompositeLayer() {
  if (!layerBackdropDepths_.empty()) {
    layerBackdropDepths_.pop_back();
  }
  if (surfaceStack_.empty() || surfaceStack_.back().kind != SurfaceKind::MaskCompositeLayer) {
    return;
  }
  SurfaceFrame frame = std::move(surfaceStack_.back());
  surfaceStack_.pop_back();
  while (clipStack_.size() > frame.clipDepth) {
    popClip();
  }
  if (lostMaskCoverage(frame.refusalsBefore)) {
    // INVARIANT: A layer that lost coverage clears the mask. Keeping the coverage below it reveals
    // content that `subtract`, `intersect` or `exclude` hides.
    releaseScratchPixmap(std::move(frame.pixmap));
    currentPixmap().fill(tiny_skia::Color::transparent);
    return;
  }
  if (frame.maskCompositeMode == MaskComposite::Add) {
    compositePixmap(frame.pixmap, 1.0);
    releaseScratchPixmap(std::move(frame.pixmap));
    return;
  }
  tiny_skia::Pixmap& dst = currentPixmap();
  const auto srcData = frame.pixmap.data();
  auto dstData = dst.data();
  const std::size_t pixelCount = std::min(srcData.size(), dstData.size()) / 4u;
  for (std::size_t i = 0; i < pixelCount; ++i) {
    const float sa = static_cast<float>(srcData[i * 4 + 3]) / 255.0f;
    const float da = static_cast<float>(dstData[i * 4 + 3]) / 255.0f;
    const auto out = static_cast<std::uint8_t>(
        std::lround(CompositeMaskChannelAlpha(sa, da, frame.maskCompositeMode) * 255.0f));
    dstData[i * 4 + 0] = out;
    dstData[i * 4 + 1] = out;
    dstData[i * 4 + 2] = out;
    dstData[i * 4 + 3] = out;
  }
  releaseScratchPixmap(std::move(frame.pixmap));
}

bool RendererTinySkia::beginPatternTile(const Box2d& tileRect,
                                        const Transform2d& targetFromPattern) {
  return beginPatternRaster(tileRect, targetFromPattern, std::nullopt);
}

bool RendererTinySkia::beginPatternWindow(const Box2d& windowRect,
                                          const Transform2d& targetFromWindow,
                                          const Vector2i& rasterSize) {
  return beginPatternRaster(windowRect, targetFromWindow, rasterSize);
}

bool RendererTinySkia::beginPatternRaster(const Box2d& tileRect,
                                          const Transform2d& targetFromPattern,
                                          const std::optional<Vector2i>& rasterSize) {
  if (rejectedFilterDepth_ != 0) {
    return false;
  }

  SurfaceFrame frame;
  frame.kind = SurfaceKind::PatternTile;
  frame.savedTransform = deviceFromLocalTransform_;
  const Transform2d deviceFromPattern = targetFromPattern * frame.savedTransform;
  const std::optional<PatternTileRasterMetrics> rasterMetrics =
      ComputePatternTileRasterMetrics(tileRect, deviceFromPattern, rasterSize);
  if (!rasterMetrics.has_value()) {
    if (PatternTileIsLost(tileRect, deviceFromPattern)) {
      cssMaskWorkBudget_->recordRefusal();
    }
    return false;
  }

  frame.patternRasterFromTile = Transform2d::Scale(rasterMetrics->rasterFromPatternScale);
  frame.targetFromPattern =
      TargetFromPatternRaster(targetFromPattern, rasterMetrics->rasterFromPatternScale);
  if (!reserveSurfaces(rasterMetrics->pixelWidth, rasterMetrics->pixelHeight)) {
    return false;
  }
  frame.pixmap = createTransparentPixmap(rasterMetrics->pixelWidth, rasterMetrics->pixelHeight);
  if (frame.pixmap.width() == 0 || frame.pixmap.height() == 0) {
    return false;
  }

  // INVARIANT: Move the clip stack, because each entry owns a mask of the size of the surface. Do
  // it after the last early return, so that a refused tile leaves the state as it was.
  frame.savedTransformStack = std::move(deviceFromLocalTransformStack_);
  frame.savedClipMask = std::move(currentClipMask_);
  frame.savedClipStack = std::move(clipStack_);
  frame.savedClipRestoreStack = std::move(clipRestoreStack_);
  frame.savedClipEpoch = clipEpoch_;
  frame.savedClipEpochStack = std::move(clipEpochStack_);

  // INVARIANT: The shapes in the tile must not take the pending pattern paints of the outer
  // element.
  frame.savedPatternFillPaint = std::move(patternFillPaint_);
  frame.savedPatternStrokePaint = std::move(patternStrokePaint_);
  frame.savedSpanPatternTiles = std::move(spanPatternTiles_);
  patternFillPaint_.reset();
  patternStrokePaint_.reset();
  spanPatternTiles_ = SpanPatternTiles();

  surfaceStack_.push_back(std::move(frame));

  deviceFromLocalTransform_ = surfaceStack_.back().patternRasterFromTile;
  deviceFromLocalTransformStack_.clear();
  currentClipMask_.reset();
  clipStack_.clear();
  clipRestoreStack_.clear();
  clipEpoch_ = 0;
  clipEpochStack_.clear();
  return true;
}

void RendererTinySkia::endPatternTile(bool forStroke, std::optional<std::uint64_t> spanSlot) {
  if (surfaceStack_.empty() || surfaceStack_.back().kind != SurfaceKind::PatternTile) {
    return;
  }

  SurfaceFrame frame = std::move(surfaceStack_.back());
  surfaceStack_.pop_back();

  deviceFromLocalTransform_ = frame.savedTransform;
  deviceFromLocalTransformStack_ = std::move(frame.savedTransformStack);
  currentClipMask_ = std::move(frame.savedClipMask);
  clipStack_ = std::move(frame.savedClipStack);
  clipRestoreStack_ = std::move(frame.savedClipRestoreStack);
  clipEpoch_ = frame.savedClipEpoch;
  clipEpochStack_ = std::move(frame.savedClipEpochStack);
  patternFillPaint_ = std::move(frame.savedPatternFillPaint);
  patternStrokePaint_ = std::move(frame.savedPatternStrokePaint);
  spanPatternTiles_ = std::move(frame.savedSpanPatternTiles);
  PatternPaintState state{std::move(frame.pixmap), frame.targetFromPattern};
  if (spanSlot.has_value()) {
    (forStroke ? spanPatternTiles_.stroke : spanPatternTiles_.fill)
        .insert_or_assign(*spanSlot, std::move(state));
  } else if (forStroke) {
    patternStrokePaint_ = std::move(state);
  } else {
    patternFillPaint_ = std::move(state);
  }
}

void RendererTinySkia::setPaint(const PaintParams& paint) {
  const auto patternEntityOf = [](const components::ResolvedPaintServer& server) -> Entity {
    const auto* ref = std::get_if<components::PaintResolvedReference>(&server);
    if (ref != nullptr && ref->reference.handle.valid() &&
        ref->reference.handle.all_of<components::ComputedPatternComponent>()) {
      return ref->reference.handle.entity();
    }
    return entt::null;
  };
  const auto reconcilePatternSlot = [&](std::optional<PatternPaintState>& slot,
                                        const components::ResolvedPaintServer& server) {
    if (!slot.has_value()) {
      return;
    }
    const Entity entity = patternEntityOf(server);
    if (slot->boundToPaint && (entity == entt::null || entity != slot->boundPatternEntity)) {
      slot.reset();
    } else {
      slot->boundToPaint = true;
      slot->boundPatternEntity = entity;
    }
  };
  reconcilePatternSlot(patternFillPaint_, paint.fill);
  reconcilePatternSlot(patternStrokePaint_, paint.stroke);
  paint_ = paint;
}

std::optional<tiny_skia::StrokeDash> RendererTinySkia::makePathStrokeDash(
    const StrokeParams& stroke, const StrokeParams& adjustedStroke, bool& onlyZeroLengthGaps) {
  std::optional<tiny_skia::StrokeDash> dash = ToTinyStrokeDash(adjustedStroke, onlyZeroLengthGaps);
  if (stroke.leftOutDashes ||
      (!adjustedStroke.dashArray.empty() && LosesDashes(dash, stroke.dashArray))) {
    cssMaskWorkBudget_->recordRefusal();
  }
  return dash;
}

const tiny_skia::Path& RendererTinySkia::resolveStrokePath(
    const PathShape& path, const std::function<const tiny_skia::Path&()>& tinyPath,
    bool openDashSeam, const std::optional<double>& gapAtStart, tiny_skia::Path& scratch) {
  if (openDashSeam) {
    return ResolveTinyPath(path, TinyPathCloseBehavior::EndWithLine, scratch,
                           cacheWiringCheckedRegistry_, frameCounters_);
  }
  if (gapAtStart.has_value()) {
    ++frameCounters_.pathConversions;
    scratch = toTinyPath(path.pathOrEmpty().withoutSubpathsUpTo(*gapAtStart));
    return scratch;
  }
  return tinyPath();
}

void RendererTinySkia::recordLostDashes(const std::optional<tiny_skia::StrokeDash>& dash,
                                        std::span<const double> lengths, std::size_t outlines) {
  if (outlines > 0 && LosesDashes(dash, lengths)) {
    cssMaskWorkBudget_->recordRefusal();
  }
}

bool RendererTinySkia::applyPathLengthAdjustment(const Path& path, StrokeParams& stroke) {
  if (stroke.dashArray.empty() || stroke.pathLength <= 0.0 || NearZero(stroke.pathLength)) {
    return true;
  }
  const std::optional<RendererDrawBudget::PathMeasurementReservation> reservation =
      drawBudget_->reservePathMeasurement();
  if (!reservation.has_value()) {
    return false;
  }

  const Path::MeasuredPath measured = path.measure(reservation->maximumWorkUnits());
  if (!drawBudget_->reconcilePathMeasurement(*reservation, measured.measurementWorkUnits(),
                                             measured.valid())) {
    return false;
  }

  if (measured.pathLength() == 0.0) {
    // INVARIANT: Dashes scaled by zero give a solid stroke, like no dashes. The stroke loses none.
    stroke.dashArray.clear();
    return true;
  }

  const double dashUnitsScale = measured.pathLength() / stroke.pathLength;
  for (double& dash : stroke.dashArray) {
    dash *= dashUnitsScale;
  }
  stroke.dashOffset *= dashUnitsScale;
  return true;
}

void RendererTinySkia::drawPathFill(const PathShape& path, const Box2d& pathBounds,
                                    const std::function<const tiny_skia::Path&()>& tinyPath,
                                    const RetainedTarget& retained) {
  const PaintLossScope losses(*cssMaskWorkBudget_, FillCanLeaveMark(paint_));
  const bool usedPatternFill = patternFillPaint_.has_value();
  std::optional<tiny_skia::Paint> fillPaint =
      paint_.drawFillComponent ? makeFillPaint(pathBounds, pathBounds) : std::nullopt;
  if (fillPaint) {
    fillPaint->antiAlias = shapeAntialias();
    const auto deviceClip = rectangularAaClip(*fillPaint);
    const tiny_skia::Rect* aaClip = deviceClip ? &*deviceClip : nullptr;
    const tiny_skia::Mask* fillMask = deviceClip ? nullptr : currentClipCoverage();
    auto pixmapView = currentPixmapView();

    RetainedSpanKey key;
    key.deviceFromLocal = deviceFromLocalTransform_;
    key.paint = *fillPaint;
    key.clipEpoch = clipEpoch_;
    key.surfaceSize = pixmapView.size();
    key.fillRule = path.fillRule;

    RetainedSpanSlot* slot = (retained && !deviceClip && !paintBorrowsPattern(*fillPaint))
                                 ? &retained.entry->fill
                                 : nullptr;
    drawRetainablePass(
        slot, key, pixmapView, fillMask, retainedSpanStats_, *cssMaskWorkBudget_,
        [&] {
          tiny_skia::Painter::fillPath(
              pixmapView, tinyPath(), *fillPaint, toTinyFillRule(path.fillRule),
              toTinyTransform(deviceFromLocalTransform_), fillMask, nullptr, aaClip);
        },
        [&](tiny_skia::SpanCapture& capture) {
          return capture.fillPath(pixmapView, tinyPath(), *fillPaint, toTinyFillRule(path.fillRule),
                                  toTinyTransform(deviceFromLocalTransform_), fillMask);
        });

    if (usedPatternFill) {
      patternFillPaint_.reset();
    }
  }
}

void RendererTinySkia::drawPath(const PathShape& path, const StrokeParams& stroke) {
  const Path& pathGeometry = path.pathOrEmpty();
  (void)drawBudget_->reserve(
      {.drawCalls = 1, .pathCommands = static_cast<std::size_t>(pathGeometry.verbCount())});
  if (currentPixmap().width() == 0 || currentPixmap().height() == 0) {
    return;
  }

  const tiny_skia::Mask* mask = currentClipCoverage();

  // INVARIANT: The outline is converted only when a pass needs it, and through the entity's cache.
  // A draw from retained coverage converts nothing, and the counter of conversions per frame stays
  // exact.
  tiny_skia::Path uncachedPath;
  const tiny_skia::Path* resolvedPath = nullptr;
  const auto tinyPath = [&]() -> const tiny_skia::Path& {
    if (resolvedPath == nullptr) {
      resolvedPath = &ResolveTinyPath(path, TinyPathCloseBehavior::Preserve, uncachedPath,
                                      cacheWiringCheckedRegistry_, frameCounters_);
    }
    return *resolvedPath;
  };

  const RetainedTarget retained = retainedTargetFor(path.sourceEntity);

  const Box2d pathBounds = PaintServerBounds(pathGeometry, paint_);
  drawPathFill(path, pathBounds, tinyPath, retained);

  const PaintLossScope strokeLosses(*cssMaskWorkBudget_,
                                    StrokeCanLeaveMark(paint_, stroke.strokeWidth));
  StrokeParams adjustedStroke = stroke;
  if (!applyPathLengthAdjustment(pathGeometry, adjustedStroke)) {
    return;
  }

  const bool usedPatternStroke = patternStrokePaint_.has_value();
  std::optional<tiny_skia::Paint> strokePaint =
      paint_.drawStrokeComponent
          ? makeStrokePaint(pathBounds, adjustedStroke, StrokeBounds(pathBounds, adjustedStroke))
          : std::nullopt;
  if (strokePaint) {
    strokePaint->antiAlias = shapeAntialias();
    tiny_skia::Stroke tinyStroke;
    tinyStroke.width = NarrowToFloat(adjustedStroke.strokeWidth);
    tinyStroke.miterLimit = NarrowToFloat(adjustedStroke.miterLimit);
    tinyStroke.lineCap = toTinyLineCap(adjustedStroke.lineCap);
    tinyStroke.lineJoin = toTinyLineJoin(adjustedStroke.lineJoin);

    bool dashHasOnlyZeroLengthGaps = false;
    tinyStroke.dash = makePathStrokeDash(stroke, adjustedStroke, dashHasOnlyZeroLengthGaps);

    // INVARIANT: A gap of zero length still ends one dash and starts the next. TinySkia joins the
    // two across ClosePath, so such a stroke closes its contours with lines and gets its caps
    // there. Fills and all other strokes keep closed contours.
    const bool openDashSeam = HasOpenDashSeam(tinyStroke.dash, dashHasOnlyZeroLengthGaps);
    tiny_skia::Path uncachedStrokePath;
    const tiny_skia::Path* resolvedStrokePath = nullptr;
    const auto strokePath = [&]() -> const tiny_skia::Path& {
      if (resolvedStrokePath == nullptr) {
        resolvedStrokePath = &resolveStrokePath(path, tinyPath, openDashSeam,
                                                adjustedStroke.gapAtStart, uncachedStrokePath);
      }
      return *resolvedStrokePath;
    };

    if (!ReserveTinyPathDashWork(tinyStroke.dash, strokePath, *drawBudget_)) {
      return;
    }

    auto pixmapView = currentPixmapView();

    RetainedSpanKey key;
    key.deviceFromLocal = deviceFromLocalTransform_;
    key.paint = *strokePaint;
    key.stroke = tinyStroke;
    key.clipEpoch = clipEpoch_;
    key.surfaceSize = pixmapView.size();
    key.openDashSeam = openDashSeam;
    key.gapAtStart = adjustedStroke.gapAtStart;

    RetainedSpanSlot* slot =
        (retained && !paintBorrowsPattern(*strokePaint)) ? &retained.entry->stroke : nullptr;
    drawRetainablePass(
        slot, key, pixmapView, mask, retainedSpanStats_, *cssMaskWorkBudget_,
        [&] { strokeIntoWithinLimits(pixmapView, strokePath(), *strokePaint, tinyStroke, mask); },
        [&](tiny_skia::SpanCapture& capture) {
          return captureStrokeWithinLimits(capture, pixmapView, strokePath(), *strokePaint,
                                           tinyStroke, mask);
        });

    if (usedPatternStroke) {
      patternStrokePaint_.reset();
    }
  }

  if (retained) {
    // INVARIANT: The entry is charged once, after both passes have written it, because fill and
    // stroke share its footprint.
    const std::size_t entryBytes = RetainedEntryBytes(*retained.entry);
    // INVARIANT: The total never goes below zero. It is kept across paths, and an unsigned wrap
    // would look like a document that holds gigabytes.
    retained.state->liveBytes -= std::min(retained.state->liveBytes, retained.entry->chargedBytes);
    retained.state->liveBytes += entryBytes;
    retained.entry->chargedBytes = entryBytes;

    // INVARIANT: Nothing uses `retained.entry` after the eviction, which removes entries.
    EvictRetainedSpansToBudget(*path.sourceEntity.registry(), frameToken_);
    retainedSpanStats_.liveBytes = retained.state->liveBytes;
    retainedSpanStats_.evictions = retained.state->evictions;
    retainedSpanStats_.documentDisabled = retained.state->disabled;
  }
}

void RendererTinySkia::drawRectFill(const Box2d& rect, const tiny_skia::Rect& tinyRect) {
  const PaintLossScope losses(*cssMaskWorkBudget_, FillCanLeaveMark(paint_));
  const bool usedPatternFill = patternFillPaint_.has_value();
  std::optional<tiny_skia::Paint> fillPaint =
      paint_.drawFillComponent ? makeFillPaint(rect, rect) : std::nullopt;
  if (fillPaint) {
    fillPaint->antiAlias = shapeAntialias();
    // INVARIANT: The intersection has one kind of edge, so a crisp rectangle under an antialiased
    // clip keeps the clip's coverage mask.
    const auto intersection =
        fillPaint->antiAlias == antialias_ ? intersectRectangularFill(rect) : std::nullopt;
    const auto fillRect =
        intersection ? ToDrawnRect(*intersection, /*outset=*/0.0, deviceFromLocalTransform_,
                                   currentPixmap().size(), polygonBudget_.get())
                     : std::optional(tinyRect);
    if (fillRect) {
      const tiny_skia::Mask* fillMask = intersection ? nullptr : currentClipCoverage();
      auto pixmapView = currentPixmapView();
      tiny_skia::Painter::fillRect(pixmapView, *fillRect, *fillPaint,
                                   toTinyTransform(deviceFromLocalTransform_), fillMask);
    }
    if (usedPatternFill) {
      patternFillPaint_.reset();
    }
  }
}

void RendererTinySkia::drawRect(const Box2d& rect, const StrokeParams& stroke) {
  (void)drawBudget_->reserve({.drawCalls = 1, .pathCommands = 5});
  if (currentPixmap().width() == 0 || currentPixmap().height() == 0) {
    return;
  }

  const PaintLossScope losses(*cssMaskWorkBudget_, ShapeCanLeaveMark(paint_, stroke.strokeWidth));
  const tiny_skia::Mask* mask = currentClipCoverage();
  const std::optional<tiny_skia::Rect> tinyRect =
      ToDrawnRect(rect, stroke.strokeWidth, deviceFromLocalTransform_, currentPixmap().size(),
                  polygonBudget_.get());
  if (!tinyRect.has_value()) {
    return;
  }

  drawRectFill(rect, *tinyRect);

  const PaintLossScope strokeLosses(*cssMaskWorkBudget_,
                                    StrokeCanLeaveMark(paint_, stroke.strokeWidth));
  const bool usedPatternStroke = patternStrokePaint_.has_value();
  std::optional<tiny_skia::Paint> strokePaint =
      paint_.drawStrokeComponent ? makeStrokePaint(rect, stroke, StrokeBounds(rect, stroke))
                                 : std::nullopt;
  if (strokePaint) {
    strokePaint->antiAlias = shapeAntialias();
    const tiny_skia::Path path = tiny_skia::Path::fromRect(*tinyRect);
    tiny_skia::Stroke tinyStroke;
    tinyStroke.width = NarrowToFloat(stroke.strokeWidth);
    tinyStroke.miterLimit = NarrowToFloat(stroke.miterLimit);
    tinyStroke.lineCap = toTinyLineCap(stroke.lineCap);
    tinyStroke.lineJoin = toTinyLineJoin(stroke.lineJoin);

    strokeWithinLimits(path, *strokePaint, tinyStroke, mask);
    if (usedPatternStroke) {
      patternStrokePaint_.reset();
    }
  }
}

void RendererTinySkia::drawEllipse(const Box2d& bounds, const StrokeParams& stroke) {
  (void)drawBudget_->reserve({.drawCalls = 1, .pathCommands = 6});
  if (currentPixmap().width() == 0 || currentPixmap().height() == 0) {
    return;
  }
  const PaintLossScope losses(*cssMaskWorkBudget_, ShapeCanLeaveMark(paint_, stroke.strokeWidth));
  const std::optional<tiny_skia::Rect> oval =
      ToDrawnRect(bounds, stroke.strokeWidth, deviceFromLocalTransform_, currentPixmap().size(),
                  polygonBudget_.get());
  if (!oval.has_value()) {
    return;
  }

  tiny_skia::PathBuilder builder;
  builder.pushOval(*oval);
  const tiny_skia::Path path = builder.finish().value_or(tiny_skia::Path());
  if (path.empty()) {
    return;
  }

  const tiny_skia::Mask* mask = currentClipCoverage();

  PaintLossScope fillLosses(*cssMaskWorkBudget_, FillCanLeaveMark(paint_));
  const bool usedPatternFill = patternFillPaint_.has_value();
  std::optional<tiny_skia::Paint> fillPaint =
      paint_.drawFillComponent ? makeFillPaint(bounds, bounds) : std::nullopt;
  if (fillPaint) {
    fillPaint->antiAlias = shapeAntialias();
    auto pixmapView = currentPixmapView();
    tiny_skia::Painter::fillPath(pixmapView, path, *fillPaint, tiny_skia::FillRule::Winding,
                                 toTinyTransform(deviceFromLocalTransform_), mask);
    if (usedPatternFill) {
      patternFillPaint_.reset();
    }
  }
  fillLosses.end();

  const PaintLossScope strokeLosses(*cssMaskWorkBudget_,
                                    StrokeCanLeaveMark(paint_, stroke.strokeWidth));
  const bool usedPatternStroke = patternStrokePaint_.has_value();
  std::optional<tiny_skia::Paint> strokePaint =
      paint_.drawStrokeComponent ? makeStrokePaint(bounds, stroke, StrokeBounds(bounds, stroke))
                                 : std::nullopt;
  if (strokePaint) {
    strokePaint->antiAlias = shapeAntialias();
    tiny_skia::Stroke tinyStroke;
    tinyStroke.width = NarrowToFloat(stroke.strokeWidth);
    tinyStroke.miterLimit = NarrowToFloat(stroke.miterLimit);
    tinyStroke.lineCap = toTinyLineCap(stroke.lineCap);
    tinyStroke.lineJoin = toTinyLineJoin(stroke.lineJoin);

    strokeWithinLimits(path, *strokePaint, tinyStroke, mask);
    if (usedPatternStroke) {
      patternStrokePaint_.reset();
    }
  }
}

namespace {

/// Returns true when \p rect has at least one edge that lies between whole device pixels.
bool HasFractionalEdge(const Box2d& rect) {
  return std::trunc(rect.topLeft.x) != rect.topLeft.x ||
         std::trunc(rect.topLeft.y) != rect.topLeft.y ||
         std::trunc(rect.bottomRight.x) != rect.bottomRight.x ||
         std::trunc(rect.bottomRight.y) != rect.bottomRight.y;
}

/// Draws \p sampledSource with antialiased rectangle coverage when its axis-aligned device
/// bounds have fractional edges, intersecting with \p clipDeviceRect to count shared edges once.
/// Returns true if the draw was handled (including clipped-to-empty), false to fall back to
/// `Painter::drawPixmap`.
bool TryDrawFractionalImageRect(tiny_skia::MutablePixmapView& pixmapView,
                                const tiny_skia::PixmapView& sampledSource,
                                const tiny_skia::PixmapPaint& paint, const Box2d& targetRect,
                                const Transform2d& deviceFromLocal,
                                const Transform2d& destFromSampledSource, bool antialias,
                                const tiny_skia::Mask* mask,
                                const std::optional<Box2d>& clipDeviceRect) {
  if (!antialias) {
    return false;
  }
  const std::optional<Box2d> deviceRect = ProjectAxisAlignedRect(targetRect, deviceFromLocal);
  if (!deviceRect.has_value() || !HasFractionalEdge(*deviceRect)) {
    return false;
  }
  Box2d clippedRect = *deviceRect;
  const tiny_skia::Mask* fillMask = mask;
  if (clipDeviceRect.has_value()) {
    clippedRect = IntersectClipRects(clippedRect, *clipDeviceRect);
    fillMask = nullptr;
  }
  const std::optional<tiny_skia::Rect> tinyDeviceRect = ToDrawnRect(
      clippedRect, /*outset=*/0.0, Transform2d(), pixmapView.size(), pixmapView.polygonBudget());
  if (!tinyDeviceRect.has_value()) {
    return true;
  }
  tiny_skia::Paint fillPaint;
  fillPaint.shader = tiny_skia::Pattern(
      sampledSource, tiny_skia::SpreadMode::Pad, paint.quality, paint.opacity,
      tiny_skia::Transform::fromRow(NarrowToFloat(destFromSampledSource.data[0]),
                                    NarrowToFloat(destFromSampledSource.data[1]),
                                    NarrowToFloat(destFromSampledSource.data[2]),
                                    NarrowToFloat(destFromSampledSource.data[3]),
                                    NarrowToFloat(destFromSampledSource.data[4]),
                                    NarrowToFloat(destFromSampledSource.data[5])));
  fillPaint.blendMode = paint.blendMode;
  fillPaint.antiAlias = true;
  fillPaint.forceHqPipeline = paint.forceHqPipeline;
  fillPaint.colorspace = tiny_skia::ColorSpace::Linear;
  tiny_skia::Painter::fillPath(pixmapView, tiny_skia::Path::fromRect(*tinyDeviceRect), fillPaint,
                               tiny_skia::FillRule::Winding, tiny_skia::Transform::identity(),
                               fillMask);
  return true;
}

}  // namespace

void RendererTinySkia::drawImagePixmap(const tiny_skia::PixmapView& source, int sourceWidth,
                                       int sourceHeight, const ImageParams& params) {
  if (sourceWidth <= 0 || sourceHeight <= 0 || params.opacity <= 0.0) {
    return;
  }
  const std::optional<tiny_skia::Rect> targetRect =
      ToDrawnRect(params.targetRect, /*outset=*/0.0, deviceFromLocalTransform_,
                  currentPixmap().size(), polygonBudget_.get());
  if (!targetRect.has_value()) {
    return;
  }

  const ImageRendering imageRendering = ResolveImageRendering(params);
  tiny_skia::PixmapView sampledSource = source;
  int sampledWidth = sourceWidth;
  int sampledHeight = sourceHeight;
  std::optional<tiny_skia::Pixmap> pixelatedIntermediate;
  if (imageRendering == ImageRendering::Pixelated) {
    const PixelatedSamplingPlan plan = MakePixelatedSamplingPlan(
        params.targetRect, sourceWidth, sourceHeight, deviceFromLocalTransform_);
    pixelatedIntermediate = CreatePixelatedIntermediate(source, plan);
    if (pixelatedIntermediate.has_value()) {
      sampledSource = pixelatedIntermediate->view();
      sampledWidth = static_cast<int>(plan.intermediateWidth);
      sampledHeight = static_cast<int>(plan.intermediateHeight);
    } else if (plan.needsIntermediate) {
      tiny_skia::Pixmap& destination = currentPixmap();
      tiny_skia::PixmapPaint paint =
          makePixmapPaint(destination, tiny_skia::FilterQuality::Nearest);
      paint.blendMode = tiny_skia::BlendMode::SourceOver;
      paint.opacity = NarrowToFloat(std::clamp(params.opacity, 0.0, 1.0));
      const tiny_skia::Mask* mask = currentClipCoverage();
      DrawProceduralPixelatedImage(source, sourceWidth, sourceHeight, plan.destFromSource,
                                   destination, paint, mask, verbose_);
      return;
    }
  }

  const Transform2d destFromSampledSource = MakeDestFromSourceTransform(
      params.targetRect, sampledWidth, sampledHeight, deviceFromLocalTransform_);

  tiny_skia::PixmapPaint paint =
      makePixmapPaint(currentPixmap(), FilterQualityForImageRendering(imageRendering));
  paint.blendMode = tiny_skia::BlendMode::SourceOver;
  paint.opacity = NarrowToFloat(std::clamp(params.opacity, 0.0, 1.0));

  const tiny_skia::Mask* mask = currentClipCoverage();
  auto pixmapView = currentPixmapView();
  const std::optional<Box2d> clipDeviceRect =
      currentClipMask_ ? currentClipMask_->deviceRect : std::nullopt;
  if (TryDrawFractionalImageRect(pixmapView, sampledSource, paint, params.targetRect,
                                 deviceFromLocalTransform_, destFromSampledSource, antialias_, mask,
                                 clipDeviceRect)) {
    return;
  }
  tiny_skia::Painter::drawPixmap(pixmapView, 0, 0, sampledSource, paint,
                                 toTinyTransform(destFromSampledSource), mask);
}

void RendererTinySkia::drawImage(const ImageResource& image, const ImageParams& params) {
  if (rejectedFilterDepth_ != 0) {
    return;
  }
  if (!HasExactRgbaPayload(image.data, image.width, image.height)) {
    return;
  }
  if (!drawBudget_->reserve({.drawCalls = 1, .imageDraws = 1, .imageBytes = image.data.size()})) {
    return;
  }

  // `ImageResource` publishes straight alpha and tiny-skia samples premultiplied, so the
  // conversion is unavoidable, but it does not have to recur. The pixels belong to the element's
  // loaded image and change only when that does, so the premultiplied form is cached on the
  // source entity and borrowed through a view; the previous code premultiplied into a fresh
  // buffer and wrapped it in a throwaway `Pixmap` on every draw of every frame.
  const std::span<const std::uint8_t> premultiplied = ResolvePremultipliedImage(
      image, params.sourceEntity, pixelScratch_, cacheWiringCheckedRegistry_, frameCounters_);
  const std::optional<tiny_skia::PixmapView> sourceView =
      tiny_skia::PixmapView::fromBytes(premultiplied, static_cast<std::uint32_t>(image.width),
                                       static_cast<std::uint32_t>(image.height));
  if (!sourceView.has_value()) {
    return;
  }

  drawImagePixmap(*sourceView, image.width, image.height, params);
}

void RendererTinySkia::drawBitmap(const RendererBitmap& bitmap, const ImageParams& params) {
  if (rejectedFilterDepth_ != 0 || params.opacity <= 0.0) {
    return;
  }
  // INVARIANT: The current surface is empty if the budget of the frame refused it.
  if (bitmap.empty() || currentPixmap().size().isEmpty()) {
    return;
  }
  if (!drawBudget_->reserve(
          {.drawCalls = 1, .imageDraws = 1, .imageBytes = bitmap.pixels.size()})) {
    return;
  }

  const std::optional<tiny_skia::Rect> targetRect =
      ToDrawnRect(params.targetRect, /*outset=*/0.0, deviceFromLocalTransform_,
                  currentPixmap().size(), polygonBudget_.get());
  if (!targetRect.has_value()) {
    return;
  }

  const std::size_t tightRowBytes = static_cast<std::size_t>(bitmap.dimensions.x) * 4u;

  // INVARIANT: A view of tiny-skia has rows without padding, so padded rows are packed first.
  // `pixelScratch_` holds the converted pixels until the view of this draw is used. No draw nests
  // in another, so one buffer is enough for all of them.
  std::optional<tiny_skia::PixmapView> sourceView;
  if (bitmap.alphaType == AlphaType::Premultiplied) {
    if (bitmap.rowBytes == tightRowBytes) {
      sourceView =
          tiny_skia::PixmapView::fromBytes(std::span<const std::uint8_t>(bitmap.pixels),
                                           static_cast<std::uint32_t>(bitmap.dimensions.x),
                                           static_cast<std::uint32_t>(bitmap.dimensions.y));
    } else {
      CopyTightRgbaRowsInto(bitmap.pixels, bitmap.dimensions.x, bitmap.dimensions.y,
                            bitmap.rowBytes, pixelScratch_);
      sourceView =
          tiny_skia::PixmapView::fromBytes(std::span<const std::uint8_t>(pixelScratch_),
                                           static_cast<std::uint32_t>(bitmap.dimensions.x),
                                           static_cast<std::uint32_t>(bitmap.dimensions.y));
    }
  } else {
    PremultiplyRgbaRowsInto(bitmap.pixels, bitmap.dimensions.x, bitmap.dimensions.y,
                            bitmap.rowBytes, pixelScratch_);
    sourceView = tiny_skia::PixmapView::fromBytes(std::span<const std::uint8_t>(pixelScratch_),
                                                  static_cast<std::uint32_t>(bitmap.dimensions.x),
                                                  static_cast<std::uint32_t>(bitmap.dimensions.y));
  }
  if (!sourceView.has_value()) {
    return;
  }

  drawImagePixmap(*sourceView, bitmap.dimensions.x, bitmap.dimensions.y,
                  BitmapBlitImageParams(params));
}

#ifdef DONNER_TEXT_ENABLED
bool RendererTinySkia::admitTextGlyphBatch(const std::vector<TextRun>& runs,
                                           std::span<const std::uint8_t> spanDrawMask,
                                           bool stroked) {
  // Each glyph reserves a fill draw call, and a stroke draw call when the text can be stroked.
  const std::size_t drawCallsPerGlyph = stroked ? 2u : 1u;
  constexpr std::size_t kMaximumCountableGlyphs = std::numeric_limits<std::size_t>::max() / 2;
  std::size_t glyphCount = 0;
  for (std::size_t runIndex = 0; runIndex < runs.size(); ++runIndex) {
    if (!spanDrawMask.empty() && (runIndex >= spanDrawMask.size() || spanDrawMask[runIndex] == 0)) {
      continue;
    }
    const TextRun& run = runs[runIndex];
    if (run.glyphs.size() > kMaximumCountableGlyphs - glyphCount) {
      textMaterializationBudget_->reject();
      drawBudget_->reject();
      return false;
    }
    glyphCount += run.glyphs.size();
  }
  // A failed reservation marks its own budget rejected; the draw budget also stops the frame's
  // remaining glyphs.
  if (!textMaterializationBudget_->reserveGlyphOccurrences(glyphCount) ||
      !drawBudget_->reserve({.drawCalls = glyphCount * drawCallsPerGlyph})) {
    drawBudget_->reject();
    return false;
  }
  return true;
}

bool RendererTinySkia::admitGlyphPredecode(
    const FontManager& fontManager, FontHandle font,
    const std::optional<FontManager::GlyphOutlineComplexity>& complexity, bool warped,
    bool& hasComplexity) {
  if (drawBudget_->rejected()) {
    return false;
  }
  hasComplexity = complexity.has_value();
  if (complexity.has_value()) {
    const std::optional<RendererTextMaterializationBudget::Cost> cost =
        GlyphPredecodeCost(*complexity, warped ? kMaximumTextPathWarpExpansion : 1u);
    return cost.has_value() && textMaterializationBudget_->reserve(*cost);
  }
  if (!fontManager.isTrustedFont(font)) {
    textMaterializationBudget_->reject();
    return false;
  }
  return true;
}

bool RendererTinySkia::admitPlacedGlyph(bool hasPredecodeComplexity, const Path& path) {
  if (hasPredecodeComplexity || path.empty()) {
    return true;
  }
  const std::optional<std::size_t> retainedBytes = path.retainedBytes();
  if (!retainedBytes.has_value() ||
      path.commands().size() > std::numeric_limits<std::size_t>::max() / 2u ||
      path.points().size() > std::numeric_limits<std::size_t>::max() / 2u ||
      *retainedBytes > std::numeric_limits<std::size_t>::max() / 2u) {
    textMaterializationBudget_->reject();
    return false;
  }
  return textMaterializationBudget_->reserve({.uniqueOutlines = 1,
                                              .commands = path.commands().size() * 2u,
                                              .points = path.points().size() * 2u,
                                              .bytes = *retainedBytes * 2u});
}

const RendererTinySkia::PatternPaintState* RendererTinySkia::spanPatternTile(
    const components::ComputedTextComponent::TextSpan& span, bool forStroke) const {
  const std::optional<std::uint64_t>& slot =
      forStroke ? span.strokePatternSlot : span.fillPatternSlot;
  if (!slot.has_value()) {
    const std::optional<PatternPaintState>& element =
        forStroke ? patternStrokePaint_ : patternFillPaint_;
    return element.has_value() ? &*element : nullptr;
  }
  const auto& tiles = forStroke ? spanPatternTiles_.stroke : spanPatternTiles_.fill;
  const auto found = tiles.find(*slot);
  return found != tiles.end() ? &found->second : nullptr;
}

const RendererTinySkia::PatternPaintState* RendererTinySkia::decorationPatternTile(
    const components::TextDecorationOrigin& decoration, bool forStroke) const {
  const std::optional<std::uint64_t>& slot =
      forStroke ? decoration.strokePatternSlot : decoration.fillPatternSlot;
  if (slot.has_value()) {
    const auto& tiles = forStroke ? spanPatternTiles_.stroke : spanPatternTiles_.fill;
    const auto found = tiles.find(*slot);
    return found != tiles.end() ? &found->second : nullptr;
  }
  const std::optional<PatternPaintState>& element =
      forStroke ? patternStrokePaint_ : patternFillPaint_;
  if (!element.has_value()) {
    return nullptr;
  }
  const bool matches = forStroke ? decoration.usesPreparedStroke(paint_.stroke)
                                 : decoration.usesPreparedFill(paint_.fill);
  return matches ? &*element : nullptr;
}

std::optional<tiny_skia::Paint> RendererTinySkia::resolveTextDecorationPaint(
    const components::TextDecorationOrigin& decoration, bool forStroke, double spanOpacity,
    const Box2d& textBounds) {
  const components::ResolvedPaintServer& server = forStroke ? decoration.stroke : decoration.fill;
  const double paintOpacity = forStroke ? decoration.strokeOpacity : decoration.fillOpacity;
  const css::RGBA spanCurrentColor = paint_.currentColor;
  const float combinedOpacity = NarrowToFloat(paintOpacity * spanOpacity);
  if ((forStroke && !(decoration.strokeWidth > 0.0)) ||
      !CanLeaveMark(server, spanCurrentColor, combinedOpacity)) {
    return std::nullopt;
  }
  const auto solidPaint = [&](const css::RGBA& rgba) {
    tiny_skia::Paint paint = makeBasePaint(antialias_);
    paint.shader = toTinyColor(rgba);
    return paint;
  };
  if (const auto* solid = std::get_if<PaintServer::Solid>(&server)) {
    return solidPaint(solid->color.resolve(spanCurrentColor, combinedOpacity));
  }
  const auto* ref = std::get_if<components::PaintResolvedReference>(&server);
  if (!ref) {
    return std::nullopt;
  }
  if (auto shader = makeGradientShader(*ref, textBounds, combinedOpacity, std::nullopt)) {
    tiny_skia::Paint paint = makeBasePaint(antialias_);
    paint.shader = std::move(*shader);
    return paint;
  }
  if (const PatternPaintState* tile = decorationPatternTile(decoration, forStroke)) {
    return patternTilePaint(*tile, combinedOpacity);
  }
  if (ref->fallback) {
    return solidPaint(ref->fallback->resolve(spanCurrentColor, combinedOpacity));
  }
  return std::nullopt;
}

tiny_skia::Paint RendererTinySkia::patternTilePaint(const PatternPaintState& tile,
                                                    float opacity) const {
  tiny_skia::Paint paint = makeBasePaint(antialias_);
  paint.shader = tiny_skia::Pattern(tile.pixmap.view(), tiny_skia::SpreadMode::Repeat,
                                    tiny_skia::FilterQuality::Bilinear, opacity,
                                    toTinyTransform(tile.targetFromPattern));
  return paint;
}

std::optional<tiny_skia::Paint> RendererTinySkia::resolveSpanFillPaint(
    const components::ComputedTextComponent::TextSpan& span,
    const std::optional<tiny_skia::Paint>& textFillPaint, const Box2d& textBounds,
    const css::Color& textFillColor) {
  const css::RGBA currentColor = paint_.currentColor;
  // INVARIANT: `opacity` and `fill-opacity` are one product, so that the alpha is quantized once.
  const float opacity = NarrowToFloat(span.fillOpacity * span.opacity);
  const auto solidPaint = [&](const css::RGBA& rgba) {
    tiny_skia::Paint paint = makeBasePaint(antialias_);
    paint.shader = toTinyColor(rgba);
    return paint;
  };

  if (const auto* solid = std::get_if<PaintServer::Solid>(&span.resolvedFill)) {
    return solidPaint(solid->color.resolve(currentColor, opacity));
  }
  if (const auto* ref = std::get_if<components::PaintResolvedReference>(&span.resolvedFill)) {
    // INVARIANT: A tspan has no bounding box, so its gradient uses that of the text element.
    if (auto shader = makeGradientShader(*ref, textBounds, opacity, std::nullopt)) {
      tiny_skia::Paint paint = makeBasePaint(antialias_);
      paint.shader = std::move(*shader);
      return paint;
    }
    if (const PatternPaintState* tile = spanPatternTile(span, /*forStroke=*/false)) {
      return patternTilePaint(*tile, opacity);
    }
    if (ref->fallback.has_value()) {
      return solidPaint(ref->fallback->resolve(currentColor, opacity));
    }
    return std::nullopt;
  }
  if (span.ownsFill()) {
    return std::nullopt;
  }
  if (span.opacity < 1.0 && textFillPaint.has_value()) {
    return solidPaint(ReappliedTextFill(paint_, textFillColor, span.opacity));
  }
  return textFillPaint;
}

namespace {

bool IsRunMaskedOut(std::size_t runIndex, std::span<const std::uint8_t> mask) {
  return !mask.empty() && (runIndex >= mask.size() || mask[runIndex] == 0);
}

bool ShouldSkipTinyRun(std::size_t runIndex, std::span<const std::uint8_t> mask, bool isBitmapFont,
                       float scale) {
  return IsRunMaskedOut(runIndex, mask) || !CanRenderTextRun(isBitmapFont, scale);
}

void ResetTinyStagedPatterns(bool retain, auto& fillPaint, auto& strokePaint, auto& spanTiles) {
  if (!retain) {
    fillPaint.reset();
    strokePaint.reset();
    spanTiles = {};
  }
}

void ApplyTinyShadowCoveragePaints(
    bool drawAsShadowCoverage, const PaintParams& paintState,
    const components::ComputedTextComponent& text, std::size_t runIndex, double elementStrokeWidth,
    double spanOpacity, double dashCoverage,
    const std::function<tiny_skia::Paint(const css::RGBA&)>& makeSolidPaint,
    std::optional<tiny_skia::Paint>& spanFillPaint,
    std::optional<tiny_skia::Paint>& spanStrokePaint) {
  if (!drawAsShadowCoverage) {
    spanFillPaint = PaintIfVisible(std::move(spanFillPaint),
                                   TextRunFillCanLeaveMark(paintState, text, runIndex));
    spanStrokePaint = PaintIfVisible(std::move(spanStrokePaint),
                                     TextRunStrokeCanLeaveMark(paintState, text, runIndex));
    return;
  }
  const auto coverage = [&](double opacity) {
    return makeSolidPaint(css::Color(css::RGBA::RGB(0, 0, 0))
                              .resolve(paintState.currentColor, NarrowToFloat(opacity)));
  };
  const bool hasSpan = runIndex < text.spans.size();
  const components::ResolvedPaintServer& fillServer = hasSpan && text.spans[runIndex].ownsFill()
                                                          ? text.spans[runIndex].resolvedFill
                                                          : paintState.fill;
  spanFillPaint = std::holds_alternative<PaintServer::None>(fillServer)
                      ? std::nullopt
                      : std::optional<tiny_skia::Paint>(coverage(spanOpacity));
  const components::ResolvedPaintServer& strokeServer =
      hasSpan ? text.spans[runIndex].resolvedStroke : paintState.stroke;
  const double strokeWidth = hasSpan ? text.spans[runIndex].strokeWidth : elementStrokeWidth;
  spanStrokePaint = strokeWidth > 0.0 && !std::holds_alternative<PaintServer::None>(strokeServer)
                        ? std::optional<tiny_skia::Paint>(coverage(spanOpacity * dashCoverage))
                        : std::nullopt;
}

void ApplyTinyShadowCoverageToDecoration(
    bool drawAsShadowCoverage, bool hasSpanDecorations,
    const components::TextDecorationOrigin& decoration, double spanOpacity, css::RGBA currentColor,
    const std::function<tiny_skia::Paint(const css::RGBA&)>& makeSolidPaint,
    std::optional<tiny_skia::Paint>& decoFillPaint,
    std::optional<tiny_skia::Paint>& decoStrokePaint) {
  if (!drawAsShadowCoverage) {
    return;
  }
  const tiny_skia::Paint coverage = makeSolidPaint(
      css::Color(css::RGBA::RGB(0, 0, 0)).resolve(currentColor, NarrowToFloat(spanOpacity)));
  if (hasSpanDecorations) {
    decoFillPaint = std::holds_alternative<PaintServer::None>(decoration.fill)
                        ? std::nullopt
                        : std::optional<tiny_skia::Paint>(coverage);
  }
  decoStrokePaint =
      decoration.strokeWidth > 0.0 && !std::holds_alternative<PaintServer::None>(decoration.stroke)
          ? std::optional<tiny_skia::Paint>(coverage)
          : std::nullopt;
}

void DrawTinyTextEmphasis(RendererTinySkia& renderer, std::span<const TextRun> runs,
                          std::span<const components::ComputedTextComponent::TextSpan> spans,
                          std::size_t runIndex, float spanFontSizePx, TextEngine& textEngine,
                          std::span<const RcString> fallbackFamilies,
                          const Transform2d& deviceFromLocalTransform, const tiny_skia::Mask* mask,
                          css::RGBA currentColor, bool drawAsShadowCoverage,
                          const std::function<tiny_skia::Paint(const css::RGBA&)>& makeSolidPaint,
                          const std::function<tiny_skia::Path(const Path&)>& toTinyPath,
                          tiny_skia::MutablePixmapView& pixmapView,
                          std::size_t& decorationWorkRemaining,
                          RendererTextMaterializationBudget& budget,
                          CrossSpanEmphasisCache& emphasisCache) {
  if (runIndex >= runs.size() || runIndex >= spans.size()) {
    return;
  }
  const TextRun& run = runs[runIndex];
  const auto& span = spans[runIndex];
  if (!span.emphasis.has_value() || run.glyphs.empty() || !run.font) {
    return;
  }
  const auto& emphasis = *span.emphasis;
  if (budget.rejected() && emphasis.style.kind == TextEmphasisStyle::Kind::String) {
    return;
  }
  const css::RGBA emphasisRgba =
      drawAsShadowCoverage
          ? css::Color(css::RGBA::RGB(0, 0, 0)).resolve(currentColor, NarrowToFloat(span.opacity))
          : css::Color(emphasis.color).resolve(currentColor, NarrowToFloat(span.opacity));
  if (emphasisRgba.a == 0) {
    return;
  }
  const tiny_skia::Paint emphasisPaint = makeSolidPaint(emphasisRgba);
  const std::size_t workBefore = decorationWorkRemaining;
  const bool refused = EmitCachedTextEmphasisPaths(
      runs, spans, runIndex, emphasis, spanFontSizePx, textEngine, decorationWorkRemaining,
      [&](const Path& path) {
        tiny_skia::Painter::fillPath(pixmapView, toTinyPath(path), emphasisPaint,
                                     tiny_skia::FillRule::Winding,
                                     toTinyTransform(deviceFromLocalTransform), mask);
      },
      emphasisCache, fallbackFamilies, MakeTextOutlineBudget(budget));
  budget.consumeDecorationWork(workBefore - decorationWorkRemaining);
  RecordRefusedDecoration(renderer, refused, /*fillLeavesMark=*/true,
                          /*strokeLeavesMark=*/false);
}

}  // namespace

#endif  // DONNER_TEXT_ENABLED

void RendererTinySkia::drawText(Registry& registry, const components::ComputedTextComponent& text,
                                const TextParams& params) {
#ifdef DONNER_TEXT_ENABLED
  if (!registry.ctx().contains<TextEngine>()) {
    maybeWarnUnsupportedText();
    return;
  }

  auto& textEngine = registry.ctx().get<TextEngine>();
  auto& fontManager = registry.ctx().get<FontManager>();

  TextDrawGeometry drawGeometry = PrepareTextDrawGeometry(registry, text, params, textEngine);
  std::vector<TextRun>& runs = drawGeometry.runs;
  const Box2d& textBounds = drawGeometry.elementBounds;
  RecordRefusedText(*this, drawGeometry, text, params.spanEffectOwner);

  (void)admitTextGlyphBatch(runs, params.spanDrawMask, TextMayStroke(text, paint_.stroke));
  if (currentPixmap().width() == 0 || currentPixmap().height() == 0) {
    return;
  }

  float scale = 0.0f;
  const tiny_skia::Mask* mask = currentClipCoverage();

  PaintLossScope elementFillLosses(*cssMaskWorkBudget_, TextElementFillIsUsed(text, runs.size()));
  std::optional<tiny_skia::Paint> fillPaint = makeFillPaint(textBounds, std::nullopt);
  elementFillLosses.end();
  // INVARIANT: The layer of the text element applies its `opacity`, so glyph alpha never contains
  // `paint_.opacity`. A span's opacity and its fill or stroke opacity are multiplied before
  // `Color::resolve` quantizes once, so text gets the same alpha as a path.
  const auto makeSolidPaint = [&](const css::RGBA& rgba) {
    tiny_skia::Paint paint = makeBasePaint(antialias_);
    paint.shader = toTinyColor(rgba);
    return paint;
  };
  const auto spanPaintOpacity = [](double paintOpacity, double spanOpacity) {
    return NarrowToFloat(paintOpacity * spanOpacity);
  };

  const bool hasStroke = params.strokeParams.strokeWidth > 0.0;
  std::optional<tiny_skia::Paint> strokePaint;
  tiny_skia::Stroke tinyStroke;
  bool dashHasOnlyZeroLengthGaps = false;
  if (hasStroke) {
    const PaintLossScope elementStrokeLosses(*cssMaskWorkBudget_,
                                             TextElementStrokeIsUsed(text, runs.size()));
    strokePaint = makeStrokePaint(textBounds, params.strokeParams, std::nullopt);
    tinyStroke.width = NarrowToFloat(params.strokeParams.strokeWidth);
    tinyStroke.miterLimit = NarrowToFloat(params.strokeParams.miterLimit);
    tinyStroke.lineCap = toTinyLineCap(params.strokeParams.lineCap);
    tinyStroke.lineJoin = toTinyLineJoin(params.strokeParams.lineJoin);
    tinyStroke.dash = ToTinyStrokeDash(params.strokeParams, dashHasOnlyZeroLengthGaps);
  }

  std::size_t decorationWorkRemaining = std::min(
      Path::kMaximumGeometryQueryWork, textMaterializationBudget_->remainingDecorationWork());
  OpenTypeSvgGlyphTextCache svgGlyphs(params.svgGlyphSelector);
  ColrGlyphReader colrReader;
  CrossSpanEmphasisCache emphasisCache;
  for (size_t runIndex = 0; runIndex < runs.size(); ++runIndex) {
    const auto& run = runs[runIndex];

    const float spanFontSizePx = run.usedFontSizePx;

    if (run.font != FontHandle()) {
      scale = textEngine.scaleForPixelHeight(run.font, spanFontSizePx);
    }

    const bool isBitmapFont = run.font && textEngine.isBitmapOnly(run.font);
    if (ShouldSkipTinyRun(runIndex, params.spanDrawMask, isBitmapFont, scale)) {
      continue;
    }

    std::optional<tiny_skia::Paint> spanFillPaint = fillPaint;
    std::optional<tiny_skia::Paint> spanStrokePaint = strokePaint;
    tiny_skia::Stroke spanTinyStroke = tinyStroke;
    DrawnDashes spanDashes{.lengths = params.strokeParams.dashArray};
    PaintOrder spanPaintOrder;
    double spanOpacity = 1.0;
    const OpenTypeSvgGlyphContextPaint svgGlyphContext = TextRunSvgGlyphContextPaint(
        {.fill = paint_.fill, .stroke = paint_.stroke, .currentColor = paint_.currentColor}, text,
        runIndex);
    // INVARIANT: All outlines of a run are collected before any is painted, because `paint-order`
    // orders the fill and the stroke of the whole run.
    TinyRunGlyphPaths runGlyphPaths(
        HasOpenDashSeam(spanTinyStroke.dash, dashHasOnlyZeroLengthGaps));
    TextChunkRanges runChunks;
    // INVARIANT: A run without glyphs paints nothing, so its paints are no loss for a mask. The
    // text element itself has such a run if all of its text is in spans.
    PaintLossScope runPaintLosses(*cssMaskWorkBudget_, !run.glyphs.empty());
    if (runIndex < text.spans.size()) {
      const auto& span = text.spans[runIndex];
      spanPaintOrder = span.paintOrder;
      spanOpacity = span.opacity;
      const css::RGBA spanCurrentColor = paint_.currentColor;
      spanDashes = ReplaceFineDashes(
          span.strokeDashLengths(), span.strokeDashOffset, span.strokeWidth, span.strokeLinecap,
          {span.strokeLinejoin, span.strokeMiterLimit}, deviceFromLocalTransform_);
      const float spanStrokeOpacity =
          spanPaintOpacity(span.strokeOpacity * spanDashes.coverage, span.opacity);

      spanFillPaint = resolveSpanFillPaint(span, fillPaint, textBounds, params.fillColor);

      spanTinyStroke.width = NarrowToFloat(span.strokeWidth);
      spanTinyStroke.miterLimit = NarrowToFloat(spanDashes.corners.miterLimit);
      spanTinyStroke.lineCap = toTinyLineCap(span.strokeLinecap);
      spanTinyStroke.lineJoin = toTinyLineJoin(spanDashes.corners.join);
      bool spanDashHasOnlyZeroLengthGaps = false;
      spanTinyStroke.dash = ToTinyStrokeDash(spanDashes.lengths, span.strokeDashOffset,
                                             spanDashHasOnlyZeroLengthGaps);
      runGlyphPaths.setOpenDashSeam(
          HasOpenDashSeam(spanTinyStroke.dash, spanDashHasOnlyZeroLengthGaps));
      runGlyphPaths.setGapAtStart(spanDashes.gapAtStart);

      if (span.strokeWidth > 0.0) {
        if (const auto* solid = std::get_if<PaintServer::Solid>(&span.resolvedStroke)) {
          spanStrokePaint =
              makeSolidPaint(solid->color.resolve(spanCurrentColor, spanStrokeOpacity));
        } else if (const auto* ref =
                       std::get_if<components::PaintResolvedReference>(&span.resolvedStroke)) {
          if (auto shader = makeGradientShader(*ref, textBounds, spanStrokeOpacity, std::nullopt)) {
            tiny_skia::Paint paint = makeBasePaint(antialias_);
            paint.shader = std::move(*shader);
            spanStrokePaint = paint;
          } else if (const PatternPaintState* tile = spanPatternTile(span, /*forStroke=*/true)) {
            spanStrokePaint = patternTilePaint(*tile, spanStrokeOpacity);
          } else if (ref->fallback.has_value()) {
            spanStrokePaint =
                makeSolidPaint(ref->fallback->resolve(spanCurrentColor, spanStrokeOpacity));
          } else {
            spanStrokePaint.reset();
          }
        } else {
          spanStrokePaint.reset();
        }
      } else {
        spanStrokePaint.reset();
      }
    }
    ApplyTinyShadowCoveragePaints(params.drawAsShadowCoverage, paint_, text, runIndex,
                                  params.strokeParams.strokeWidth, spanOpacity, spanDashes.coverage,
                                  makeSolidPaint, spanFillPaint, spanStrokePaint);
    runPaintLosses.end();

    // SPEC: CSS Text Decoration 3 sections 2 and 5.1 (Painting Order of Text Decorations), adopted
    // by SVG 2 section 11.11: underlines and overlines are painted beneath the text and
    // line-throughs above it. The paint and the font metrics are those of the element that declares
    // the decoration.
    const bool hasSpan = runIndex < text.spans.size();
    const TextDecoration spanDecoration =
        hasSpan ? text.spans[runIndex].textDecoration : TextDecoration::None;
    const auto drawDecorations = [&](TextDecoration emittedLines) {
      if (!hasDrawableDecoration(spanDecoration) || run.glyphs.empty() || !run.font) {
        return;
      }
      const auto& span = text.spans[runIndex];
      components::TextDecorationOrigin fallback;
      fallback.lines = spanDecoration;
      const auto origins = span.decorations
                               ? span.decorations->origins()
                               : std::span<const components::TextDecorationOrigin>(&fallback, 1);
      ForEachEmittingOrigin(
          origins, emittedLines, [&](const components::TextDecorationOrigin& decoration) {
            std::optional<tiny_skia::Paint> decoFillPaint =
                span.decorations ? resolveTextDecorationPaint(decoration, /*forStroke=*/false,
                                                              span.opacity, textBounds)
                                 : spanFillPaint;
            std::optional<tiny_skia::Paint> decoStrokePaint = resolveTextDecorationPaint(
                decoration, /*forStroke=*/true, span.opacity, textBounds);
            ApplyTinyShadowCoverageToDecoration(
                params.drawAsShadowCoverage, static_cast<bool>(span.decorations), decoration,
                span.opacity, paint_.currentColor, makeSolidPaint, decoFillPaint, decoStrokePaint);

            auto drawDecoPath = [&](const Path& path) {
              const tiny_skia::Path tinyPath = toTinyPath(path);
              auto pixmapView = currentPixmapView();
              const auto fillDecoration = [&]() {
                if (decoFillPaint) {
                  tiny_skia::Painter::fillPath(pixmapView, tinyPath, *decoFillPaint,
                                               tiny_skia::FillRule::Winding,
                                               toTinyTransform(deviceFromLocalTransform_), mask);
                }
              };
              const auto strokeDecoration = [&]() {
                if (decoStrokePaint) {
                  tiny_skia::Stroke stroke;
                  stroke.width = NarrowToFloat(decoration.strokeWidth);
                  strokeIntoWithinLimits(pixmapView, tinyPath, *decoStrokePaint, stroke, mask);
                }
              };
              PaintFillAndStroke(decoration.paintOrder, fillDecoration, strokeDecoration);
            };
            const std::size_t workBefore = decorationWorkRemaining;
            const bool refused = EmitTextDecorationPaths(
                run, decoration, emittedLines, origins.size(), spanFontSizePx, textEngine,
                deviceFromLocalTransform_, decorationWorkRemaining, drawDecoPath);
            textMaterializationBudget_->consumeDecorationWork(workBefore - decorationWorkRemaining);
            RecordRefusedDecoration(*this, refused, decoFillPaint.has_value(),
                                    decoStrokePaint.has_value());
          });
    };

    drawDecorations(kDecorationLinesBeneathText);

    // INVARIANT: A color glyph is queued at its place between the outlines, so a later glyph can
    // cover an earlier one.
    TinyColorGlyphRun colorGlyphs(run.glyphs.size());
    std::vector<std::size_t> outlineGlyphIndices;
    outlineGlyphIndices.reserve(run.glyphs.size());
    for (std::size_t glyphIndex = 0; glyphIndex < run.glyphs.size(); ++glyphIndex) {
      const TextGlyph& glyph = run.glyphs[glyphIndex];
      runChunks.noteGlyph(glyph, runGlyphPaths.size());
      if (glyph.glyphIndex == 0) {
        continue;
      }
      ++frameCounters_.textGlyphMaterializations;
      const GlyphFaceScale face = ResolveGlyphFace(textEngine, run, glyph, scale, isBitmapFont);

      PaintLossScope colorGlyphLosses(*cssMaskWorkBudget_, spanOpacity > 0.0);
      const TinyColorGlyphResult colorResult = PrepareTinyColorGlyph(
          *this, registry, fontManager, textEngine, run, glyph, face, spanFontSizePx, glyphIndex,
          deviceFromLocalTransform_, svgGlyphContext, *textMaterializationBudget_, *drawBudget_,
          params.shouldCancel, svgGlyphs, colrReader,
          [&](const ColrGlyphLayer& layer, bool& hasComplexity) {
            return admitGlyphPredecode(
                fontManager, face.font,
                textEngine.colrLayerComplexity(face.font, layer, run.fontVariationSettings), false,
                hasComplexity);
          },
          [&](bool hasComplexity, const Path& layerPath) {
            return admitPlacedGlyph(hasComplexity, layerPath);
          },
          colorGlyphs);
      colorGlyphLosses.end();
      if (colorResult == TinyColorGlyphResult::Aborted) {
        return;
      }
      if (colorResult == TinyColorGlyphResult::Queued) {
        continue;
      }

      // INVARIANT: The placement comes from PlacedTextGeometry, as in RendererGeode, so both
      // renderers place a glyph alike. A bitmap glyph has no outline.
      Path glyphPath;
      if (!face.bitmapOnly) {
        bool hasComplexity = false;
        if (!admitGlyphPredecode(fontManager, face.font,
                                 textEngine.glyphOutlineComplexity(face.font, glyph.glyphIndex,
                                                                   run.fontVariationSettings),
                                 static_cast<bool>(run.stretchedTextPath), hasComplexity)) {
          drawBudget_->reject();
          return;
        }
        glyphPath = PlacedGlyphOutline(textEngine, face.font, run, glyph, face.scale,
                                       TextWarpToleranceFor(deviceFromLocalTransform_));
        if (!admitPlacedGlyph(hasComplexity, glyphPath)) {
          drawBudget_->reject();
          return;
        }
      }

      if (glyphPath.empty()) {
        continue;
      }

      // INVARIANT: `glyphPath` contains the glyph's placement. Only the renderer's current
      // transform still applies to it.
      runGlyphPaths.add(glyphPath);
      outlineGlyphIndices.push_back(glyphIndex);
    }

    auto pixmapView = currentPixmapView();
    const auto drawRunFill = [&]() {
      PaintTinyTextRunWithColorGlyphs(
          *this, pixmapView, runGlyphPaths.fill(), outlineGlyphIndices, colorGlyphs, run.glyphs,
          spanFillPaint, toTinyTransform(deviceFromLocalTransform_), mask, *drawBudget_,
          spanOpacity, deviceFromLocalTransform_,
          [&] {
            return makePixmapPaint(currentPixmap(),
                                   FilterQualityForImageRendering(ImageRendering::Auto));
          },
          makeSolidPaint,
          [&](const InlineGradient& gradient, const Transform2d& localFromGradient) {
            return MakeColrGradientPaint(makeSolidPaint(css::RGBA(0, 0, 0, 0xFF)), *drawBudget_,
                                         *cssMaskWorkBudget_, gradient, localFromGradient);
          },
          [](const Path& p) { return toTinyPath(p); });
    };
    const auto drawRunStroke = [&]() {
      if (!spanStrokePaint) {
        return;
      }
      recordLostDashes(spanTinyStroke.dash, spanDashes.lengths, runGlyphPaths.size());
      // INVARIANT: The glyph strokes of one text chunk are one path, so an overlap of adjacent
      // glyphs is covered once. A dashed run charges the frame's dash work before any of it is
      // stroked, so a refused run draws no part of its stroke.
      StrokeTinyTextRun(
          pixmapView, runGlyphPaths.stroke(), runChunks, *spanStrokePaint, spanTinyStroke,
          toTinyTransform(deviceFromLocalTransform_), mask, [&] { return frameStrokeLimits(); },
          [&](const tiny_skia::StrokeLimits& limits) { return chargeStroke(limits); },
          *textMaterializationBudget_, *drawBudget_, frameCounters_.limitedStrokes);
    };

    bool fillDrawn = false;
    bool strokeDrawn = false;
    for (const PaintComponent component : spanPaintOrder.order) {
      if (component == PaintComponent::Fill && !fillDrawn) {
        drawRunFill();
        fillDrawn = true;
      } else if (component == PaintComponent::Stroke && !strokeDrawn) {
        drawRunStroke();
        strokeDrawn = true;
      }
    }

    // SPEC: CSS Text Decoration 3 section 5.1 paints emphasis marks beneath line-throughs.
    DrawTinyTextEmphasis(
        *this, runs, text.spans, runIndex, spanFontSizePx, textEngine,
        std::span<const RcString>(params.fontFamilies.data(), params.fontFamilies.size()),
        deviceFromLocalTransform_, mask, paint_.currentColor, params.drawAsShadowCoverage,
        makeSolidPaint, [](const Path& p) { return toTinyPath(p); }, pixmapView,
        decorationWorkRemaining, *textMaterializationBudget_, emphasisCache);
    drawDecorations(TextDecoration::LineThrough);
  }

  // INVARIANT: A staged pattern belongs to one draw unless a shadow pass keeps it for the
  // foreground pass. One that stays past that would paint the next shape.
  ResetTinyStagedPatterns(params.retainStagedPatterns, patternFillPaint_, patternStrokePaint_,
                          spanPatternTiles_);
#else
  (void)text;
  (void)params;
  maybeWarnUnsupportedText();
#endif
}

RendererBitmap RendererTinySkia::takePremultipliedSnapshot() const {
  RendererBitmap snapshot;
  snapshot.dimensions = Vector2i(width(), height());
  snapshot.rowBytes = static_cast<std::size_t>(width()) * 4u;
  snapshot.alphaType = AlphaType::Premultiplied;
  if (frame_.width() == 0 || frame_.height() == 0) {
    return snapshot;
  }

  // `frame_` already stores premultiplied RGBA8; copy it directly so compositor
  // tile blits avoid the unpremultiply -> repremultiply quantization round-trip.
  const std::span<const std::uint8_t> framePixels = frame_.data();
  snapshot.pixels.assign(framePixels.begin(), framePixels.end());
  return snapshot;
}

RendererBitmap RendererTinySkia::takeSnapshot() const {
  RendererBitmap snapshot = takePremultipliedSnapshot();
  // Publish straight alpha for external callers (PNG export, tests, editor).
  snapshot.alphaType = AlphaType::Unpremultiplied;
  if (snapshot.pixels.empty()) {
    return snapshot;
  }
  UnpremultiplyRgbaInPlace(snapshot.pixels);
  return snapshot;
}

bool RendererTinySkia::save(const char* filename) {
  const RendererBitmap snapshot = takeSnapshot();
  if (snapshot.empty()) {
    return false;
  }

  return RendererImageIO::writeRgbaPixelsToPngFile(filename, snapshot.pixels, snapshot.dimensions.x,
                                                   snapshot.dimensions.y);
}

std::unique_ptr<RendererInterface> RendererTinySkia::createOffscreenInstance() const {
  auto renderer = std::make_unique<RendererTinySkia>(verbose_);
  renderer->filterExecutionBudget_ = filterExecutionBudget_;
  renderer->ownsFilterExecutionBudget_ = false;
  renderer->filterPreparationBudget_ = filterPreparationBudget_;
  renderer->ownsFilterPreparationBudget_ = false;
  renderer->cssMaskWorkBudget_ = cssMaskWorkBudget_;
  renderer->ownsCssMaskWorkBudget_ = false;
  renderer->drawBudget_ = drawBudget_;
  renderer->ownsDrawBudget_ = false;
  renderer->surfaceBudget_ = surfaceBudget_;
  renderer->ownsSurfaceBudget_ = false;
  renderer->dashedPathWorkBudget_ = dashedPathWorkBudget_;
  renderer->polygonBudget_ = polygonBudget_;
  renderer->strokeOutputPointLimit_ = strokeOutputPointLimit_;
  renderer->textMaterializationBudget_ = textMaterializationBudget_;
  renderer->ownsTextMaterializationBudget_ = false;
  return renderer;
}

RendererSurfaceBudget* RendererTinySkia::surfaceBudget() {
  return surfaceBudget_.get();
}

RendererFilterPreparationBudget* RendererTinySkia::filterPreparationBudget() {
  return filterPreparationBudget_.get();
}

RendererCssMaskWorkBudget* RendererTinySkia::cssMaskWorkBudget() {
  return cssMaskWorkBudget_.get();
}

RendererTextMaterializationBudget* RendererTinySkia::textMaterializationBudget() {
  return textMaterializationBudget_.get();
}

void RendererTinySkia::strokeWithinLimits(const tiny_skia::Path& path,
                                          const tiny_skia::Paint& paint,
                                          const tiny_skia::Stroke& stroke,
                                          const tiny_skia::Mask* mask) {
  auto pixmapView = currentPixmapView();
  strokeIntoWithinLimits(pixmapView, path, paint, stroke, mask);
}

void RendererTinySkia::strokeIntoWithinLimits(tiny_skia::MutablePixmapView& target,
                                              const tiny_skia::Path& path,
                                              const tiny_skia::Paint& paint,
                                              const tiny_skia::Stroke& stroke,
                                              const tiny_skia::Mask* mask) {
  if (drawBudget_->rejected()) {
    return;
  }
  ++frameCounters_.limitedStrokes;
  tiny_skia::StrokeLimits limits = frameStrokeLimits();
  tiny_skia::Painter::strokePath(target, path, paint, stroke,
                                 toTinyTransform(deviceFromLocalTransform_), mask, nullptr,
                                 &limits);
  (void)chargeStroke(limits);
}

bool RendererTinySkia::captureStrokeWithinLimits(tiny_skia::SpanCapture& capture,
                                                 tiny_skia::MutablePixmapView& target,
                                                 const tiny_skia::Path& path,
                                                 const tiny_skia::Paint& paint,
                                                 const tiny_skia::Stroke& stroke,
                                                 const tiny_skia::Mask* mask) {
  if (drawBudget_->rejected()) {
    return false;
  }
  tiny_skia::StrokeLimits limits = frameStrokeLimits();
  const bool captured = capture.strokePath(
      target, path, paint, stroke, toTinyTransform(deviceFromLocalTransform_), mask, &limits);
  return chargeStroke(limits) && captured;
}

tiny_skia::StrokeLimits RendererTinySkia::frameStrokeLimits() const {
  return tiny_skia::StrokeLimits{
      .maxMeasureSteps = dashedPathWorkBudget_->remainingMeasureSteps(),
      .maxOutlinePoints =
          std::min(strokeOutputPointLimit_, drawBudget_->remainingStrokeOutputPoints())};
}

bool RendererTinySkia::chargeStroke(const tiny_skia::StrokeLimits& limits) {
  if (limits.exceeded || !dashedPathWorkBudget_->reserveMeasureSteps(limits.measureSteps) ||
      !drawBudget_->reserveStrokeOutputPoints(limits.outlinePoints)) {
    drawBudget_->reject();
    return false;
  }
  if (limits.lost) {
    cssMaskWorkBudget_->recordRefusal();
  }
  return true;
}

void RendererTinySkia::setStrokeOutputPointLimitForTesting(std::size_t maximumPoints) {
  strokeOutputPointLimit_ = std::min(strokeOutputPointLimit_, maximumPoints);
}

void RendererTinySkia::setFrameStrokeOutputPointLimitForTesting(std::size_t maximumPoints) {
  drawBudget_->setStrokeOutputPointLimitForTesting(maximumPoints);
}

void RendererTinySkia::setFrameDashMeasureStepLimitForTesting(std::size_t maximumSteps) {
  dashedPathWorkBudget_->maximumMeasureSteps =
      std::min(dashedPathWorkBudget_->maximumMeasureSteps, maximumSteps);
}

void RendererTinySkia::setDashWorkBudgetForTesting(std::size_t maximumWorkUnits) {
  drawBudget_->setDashWorkLimitForTesting(maximumWorkUnits);
}

void RendererTinySkia::setGradientStopBudgetForTesting(std::size_t maximumStops) {
  drawBudget_->setGradientStopLimitForTesting(maximumStops);
}

void RendererTinySkia::setMaximumGlyphs(std::size_t maximumGlyphs) {
#ifdef DONNER_TEXT_ENABLED
  textMaterializationBudget_->setMaximumGlyphs(maximumGlyphs);
#else
  (void)maximumGlyphs;
#endif
}

std::size_t RendererTinySkia::maximumGlyphs() const {
#ifdef DONNER_TEXT_ENABLED
  return textMaterializationBudget_->maximumGlyphs();
#else
  return 0;
#endif
}

void RendererTinySkia::setTextMaterializationBudgetForTesting(
    RendererTextMaterializationBudget::Cost limits) {
  textMaterializationBudget_->setLimitsForTesting(limits);
}

RendererResourceStats RendererTinySkia::resourceStats() const {
  RendererResourceStats stats{
      .surfaceBudgetSupported = true,
      .surfaceCount = surfaceBudget_->surfaces(),
      .surfaceBytes = surfaceBudget_->bytes(),
      .surfacePeakBytes = surfaceBudget_->peakBytes(),
      .surfaceRefusedRequestBytes = surfaceBudget_->refusedRequestBytes(),
      .surfaceLimitBytes = surfaceBudget_->limitBytes(),
      .surfaceBudgetRejected = surfaceBudget_->rejected(),
      .drawBudgetSupported = true,
      .drawCalls = drawBudget_->drawCalls(),
      .pathCommands = drawBudget_->pathCommands(),
      .pathMeasurementWorkSupported = true,
      .pathMeasurementWorkUnits = drawBudget_->pathMeasurementWorkUnits(),
      .gradientStops = drawBudget_->gradientStops(),
      .imageDraws = drawBudget_->imageDraws(),
      .imageBytes = drawBudget_->imageBytes(),
      .strokeOutputPoints = drawBudget_->strokeOutputPoints(),
      .dashWorkUnits = drawBudget_->dashWorkUnits(),
      .dashMeasureSteps = dashedPathWorkBudget_->measureSteps,
      .drawBudgetRejected = drawBudget_->rejected(),
      .textMaterializationBudgetSupported = true,
      .textUniqueOutlines = textMaterializationBudget_->uniqueOutlines(),
      .textMaterializationCommands = textMaterializationBudget_->commands(),
      .textMaterializationPoints = textMaterializationBudget_->points(),
      .textMaterializationBytes = textMaterializationBudget_->bytes(),
      .textGlyphDecodeWork = textMaterializationBudget_->decodeWork(),
      .textGlyphOccurrences = textMaterializationBudget_->glyphOccurrences(),
      .textMaterializationBudgetRejected = textMaterializationBudget_->rejected(),
  };
#ifdef DONNER_FILTERS_ENABLED
  stats.filterBudgetSupported = true;
  stats.filterExecutions = filterExecutionBudget_->executions();
  stats.filterWorkUnits = filterExecutionBudget_->workUnits();
  stats.filterRetainedBytes = filterExecutionBudget_->retainedBytes();
  stats.filterCaptureBytesReserved = filterExecutionBudget_->captureBytesReserved();
  stats.filterGraphsRefused = filterExecutionBudget_->refusedGraphs();
  stats.filterBudgetRejected =
      filterExecutionBudget_->rejected() || filterExecutionBudget_->refusedGraphs() != 0;
#endif
  return stats;
}

int RendererTinySkia::width() const {
  return static_cast<int>(frame_.width());
}

int RendererTinySkia::height() const {
  return static_cast<int>(frame_.height());
}

tiny_skia::Pixmap& RendererTinySkia::currentPixmap() {
  if (rejectedFilterDepth_ != 0 || drawBudget_->rejected() || clipMaskAllocationRejected_) {
    return rejectedPixmap_;
  }
  return surfaceStack_.empty() ? frame_ : surfaceStack_.back().pixmap;
}

const tiny_skia::Pixmap& RendererTinySkia::currentPixmap() const {
  if (rejectedFilterDepth_ != 0 || drawBudget_->rejected() || clipMaskAllocationRejected_) {
    return rejectedPixmap_;
  }
  return surfaceStack_.empty() ? frame_ : surfaceStack_.back().pixmap;
}

tiny_skia::MutablePixmapView RendererTinySkia::currentPixmapView() {
  return currentPixmap().mutableView(polygonBudget_.get());
}

bool RendererTinySkia::shapeAntialias() const {
  return antialias_ && ShapeRenderingUsesAntialias(paint_.shapeRendering);
}

const tiny_skia::Mask* RendererTinySkia::currentClipCoverage() const {
  return currentClipMask_ ? &currentClipMask_->coverage : nullptr;
}

std::optional<tiny_skia::Rect> RendererTinySkia::rectangularAaClip(
    const tiny_skia::Paint& paint) const {
  if (!paint.antiAlias || !currentClipMask_ || !currentClipMask_->deviceRect) {
    return std::nullopt;
  }
  const Box2d& rect = *currentClipMask_->deviceRect;
  const std::array edges{rect.topLeft.x, rect.topLeft.y, rect.bottomRight.x, rect.bottomRight.y};
  // Pixel-aligned clips have binary coverage, which the retained mask path can replay exactly.
  if (std::ranges::all_of(edges, [](double edge) { return std::trunc(edge) == edge; })) {
    return std::nullopt;
  }
  return toTinyRect(rect);
}

std::optional<Box2d> RendererTinySkia::intersectRectangularFill(const Box2d& bounds) const {
  if (!currentClipMask_ || !currentClipMask_->deviceRect ||
      !ProjectAxisAlignedRect(bounds, deviceFromLocalTransform_)) {
    return std::nullopt;
  }
  const Box2d localClip =
      deviceFromLocalTransform_.inverse().transformBox(*currentClipMask_->deviceRect);
  return IntersectClipRects(bounds, localClip);
}

std::optional<tiny_skia::Mask> RendererTinySkia::takeReusableClipMask(std::uint32_t width,
                                                                      std::uint32_t height) {
  const auto found = std::ranges::find_if(reusableClipMasks_, [&](const tiny_skia::Mask& mask) {
    return mask.width() == width && mask.height() == height;
  });
  if (found == reusableClipMasks_.end()) {
    return std::nullopt;
  }
  tiny_skia::Mask mask = std::move(*found);
  reusableClipMasks_.erase(found);
  return mask;
}

std::optional<tiny_skia::Mask> RendererTinySkia::buildClipMask(const ResolvedClip& clip) {
  if (clip.empty()) {
    return std::nullopt;
  }

  if (verbose_) {
    LogClipMaskHeader(clip, deviceFromLocalTransform_);
  }

  const int maskWidth = static_cast<int>(currentPixmap().width());
  const int maskHeight = static_cast<int>(currentPixmap().height());
  if (clip.clipRect.has_value() && clip.clipPaths.empty()) {
    if (std::optional<tiny_skia::Mask> mask = takeReusableClipMask(
            static_cast<std::uint32_t>(maskWidth), static_cast<std::uint32_t>(maskHeight))) {
      drawRectIntoMask(*mask, *clip.clipRect, deviceFromLocalTransform_, antialias_,
                       *polygonBudget_);
      return mask;
    }
  }
  ClipMaskBuilder builder(*surfaceBudget_, *polygonBudget_, maskWidth, maskHeight,
                          clip.clipPathUnitsTransform, deviceFromLocalTransform_, antialias_,
                          verbose_);
  std::optional<tiny_skia::Mask> rectMask = builder.buildRect(clip.clipRect);
  std::optional<tiny_skia::Mask> pathMask = builder.buildPaths(clip.clipPaths);
  std::optional<tiny_skia::Mask> result =
      CombineClipMasks(std::move(rectMask), std::move(pathMask));

  if (verbose_) {
    std::cout << "\n";
  }

  if (builder.allocationFailed()) {
    return std::nullopt;
  }
  return result;
}

std::optional<tiny_skia::Shader> RendererTinySkia::makeGradientShader(
    const components::PaintResolvedReference& ref, const Box2d& bounds, float opacity,
    const std::optional<Box2d>& paintedBounds) {
  bool lost = false;
  std::optional<tiny_skia::Shader> shader = instantiateGradientShader(
      *drawBudget_, ref, bounds, paint_.viewBox, paint_.currentColor, opacity, lost);
  if (lost && CanLeaveMark(ref, paint_.currentColor, opacity) &&
      (!paintedBounds.has_value() ||
       IsVisibleOnSurface(*paintedBounds, deviceFromLocalTransform_,
                          Vector2d(currentPixmap().width(), currentPixmap().height())))) {
    cssMaskWorkBudget_->recordRefusal();
  }
  return shader;
}

std::optional<tiny_skia::Paint> RendererTinySkia::makeFillPaint(
    const Box2d& bounds, const std::optional<Box2d>& paintedBounds) {
  if (std::holds_alternative<PaintServer::None>(paint_.fill)) {
    return std::nullopt;
  }

  tiny_skia::Paint paint = makeBasePaint(antialias_);

  if (patternFillPaint_.has_value()) {
    paint.shader =
        tiny_skia::Pattern(patternFillPaint_->pixmap.view(), tiny_skia::SpreadMode::Repeat,
                           tiny_skia::FilterQuality::Bilinear, NarrowToFloat(paint_.fillOpacity),
                           toTinyTransform(patternFillPaint_->targetFromPattern));
    return paint;
  }

  const css::RGBA currentColor = paint_.currentColor;
  const float fillOpacity = NarrowToFloat(paint_.fillOpacity);

  if (const auto* solid = std::get_if<PaintServer::Solid>(&paint_.fill)) {
    paint.shader = toTinyColor(solid->color.resolve(currentColor, fillOpacity));
    return paint;
  }

  if (std::holds_alternative<std::shared_ptr<const InlineGradient>>(paint_.fill)) {
    return tryMakeInlineGradientPaint(paint, *drawBudget_, *cssMaskWorkBudget_, paint_.fill,
                                      currentColor, fillOpacity);
  }

  if (const auto* ref = std::get_if<components::PaintResolvedReference>(&paint_.fill)) {
    if (std::optional<tiny_skia::Shader> shader =
            makeGradientShader(*ref, bounds, fillOpacity, paintedBounds)) {
      paint.shader = std::move(*shader);
      return paint;
    }

    if (ref->fallback.has_value()) {
      paint.shader = toTinyColor(ref->fallback->resolve(currentColor, fillOpacity));
      return paint;
    }
  }

  return std::nullopt;
}

std::optional<tiny_skia::Paint> RendererTinySkia::makeStrokePaint(
    const Box2d& bounds, const StrokeParams& stroke, const std::optional<Box2d>& paintedBounds) {
  if (std::holds_alternative<PaintServer::None>(paint_.stroke) || stroke.strokeWidth <= 0.0) {
    return std::nullopt;
  }

  tiny_skia::Paint paint = makeBasePaint(antialias_);

  if (patternStrokePaint_.has_value()) {
    paint.shader =
        tiny_skia::Pattern(patternStrokePaint_->pixmap.view(), tiny_skia::SpreadMode::Repeat,
                           tiny_skia::FilterQuality::Bilinear, NarrowToFloat(paint_.strokeOpacity),
                           toTinyTransform(patternStrokePaint_->targetFromPattern));
    return paint;
  }

  const css::RGBA currentColor = paint_.currentColor;
  const float strokeOpacity = NarrowToFloat(paint_.strokeOpacity);

  if (const auto* solid = std::get_if<PaintServer::Solid>(&paint_.stroke)) {
    paint.shader = toTinyColor(solid->color.resolve(currentColor, strokeOpacity));
    return paint;
  }

  if (std::holds_alternative<std::shared_ptr<const InlineGradient>>(paint_.stroke)) {
    return tryMakeInlineGradientPaint(paint, *drawBudget_, *cssMaskWorkBudget_, paint_.stroke,
                                      currentColor, strokeOpacity);
  }

  if (const auto* ref = std::get_if<components::PaintResolvedReference>(&paint_.stroke)) {
    if (std::optional<tiny_skia::Shader> shader =
            makeGradientShader(*ref, bounds, strokeOpacity, paintedBounds)) {
      paint.shader = std::move(*shader);
      return paint;
    }

    if (ref->fallback.has_value()) {
      paint.shader = toTinyColor(ref->fallback->resolve(currentColor, strokeOpacity));
      return paint;
    }
  }

  return std::nullopt;
}

tiny_skia::Pixmap RendererTinySkia::createTransparentPixmap(int width, int height) const {
  if (width <= 0 || height <= 0) {
    return tiny_skia::Pixmap();
  }

  // INVARIANT: Pixmap::fromSize returns zeroed pixels, so another clear would only write each
  // surface twice.
  auto maybePixmap = tiny_skia::Pixmap::fromSize(static_cast<std::uint32_t>(width),
                                                 static_cast<std::uint32_t>(height));
  if (!maybePixmap.has_value()) {
    cssMaskWorkBudget_->recordRefusal();
    return tiny_skia::Pixmap();
  }

  return std::move(*maybePixmap);
}

tiny_skia::Pixmap RendererTinySkia::acquireScratchPixmap(int width, int height) {
  if (width <= 0 || height <= 0) {
    return tiny_skia::Pixmap();
  }
  const auto targetWidth = static_cast<std::uint32_t>(width);
  const auto targetHeight = static_cast<std::uint32_t>(height);
  for (std::size_t i = 0; i < scratchPixmapPool_.size(); ++i) {
    tiny_skia::Pixmap& candidate = scratchPixmapPool_[i];
    if (candidate.width() == targetWidth && candidate.height() == targetHeight) {
      tiny_skia::Pixmap reused = std::move(candidate);
      if (i + 1 < scratchPixmapPool_.size()) {
        scratchPixmapPool_[i] = std::move(scratchPixmapPool_.back());
      }
      scratchPixmapPool_.pop_back();
      reused.fill(tiny_skia::Color::transparent);
      return reused;
    }
  }
  return createTransparentPixmap(width, height);
}

void RendererTinySkia::releaseScratchPixmap(tiny_skia::Pixmap pixmap) {
  const std::size_t bytes = pixmap.data().size();
  if (bytes == 0 || bytes > kMaxScratchPixmapPoolBytes) {
    return;
  }
  std::size_t poolBytes = 0;
  for (const tiny_skia::Pixmap& entry : scratchPixmapPool_) {
    poolBytes += entry.data().size();
  }
  while (!scratchPixmapPool_.empty() && (scratchPixmapPool_.size() >= kMaxScratchPixmaps ||
                                         bytes > kMaxScratchPixmapPoolBytes - poolBytes)) {
    poolBytes -= scratchPixmapPool_.front().data().size();
    scratchPixmapPool_.erase(scratchPixmapPool_.begin());
  }
  scratchPixmapPool_.push_back(std::move(pixmap));
}

void RendererTinySkia::releaseFramePixmaps(SurfaceFrame& frame) {
  releaseScratchPixmap(std::move(frame.pixmap));
  if (frame.fillPaintPixmap.has_value()) {
    releaseScratchPixmap(std::move(*frame.fillPaintPixmap));
    frame.fillPaintPixmap.reset();
  }
  if (frame.strokePaintPixmap.has_value()) {
    releaseScratchPixmap(std::move(*frame.strokePaintPixmap));
    frame.strokePaintPixmap.reset();
  }
}

void RendererTinySkia::compositePixmap(const tiny_skia::Pixmap& pixmap, double opacity,
                                       MixBlendMode blendMode) {
  compositePixmapInto(currentPixmap(), pixmap, opacity, blendMode);
}

/// Map donner MixBlendMode to tiny_skia::BlendMode.
/// @param mode Donner blend mode to map.
static tiny_skia::BlendMode toTinyBlendMode(MixBlendMode mode) {
  using Mode = tiny_skia::BlendMode;
  static constexpr auto kModes = [] {
    std::array<Mode, static_cast<std::size_t>(MixBlendMode::PlusLighter) + 1> modes{};
    modes[static_cast<std::size_t>(MixBlendMode::Normal)] = Mode::SourceOver;
    modes[static_cast<std::size_t>(MixBlendMode::Multiply)] = Mode::Multiply;
    modes[static_cast<std::size_t>(MixBlendMode::Screen)] = Mode::Screen;
    modes[static_cast<std::size_t>(MixBlendMode::Overlay)] = Mode::Overlay;
    modes[static_cast<std::size_t>(MixBlendMode::Darken)] = Mode::Darken;
    modes[static_cast<std::size_t>(MixBlendMode::Lighten)] = Mode::Lighten;
    modes[static_cast<std::size_t>(MixBlendMode::ColorDodge)] = Mode::ColorDodge;
    modes[static_cast<std::size_t>(MixBlendMode::ColorBurn)] = Mode::ColorBurn;
    modes[static_cast<std::size_t>(MixBlendMode::HardLight)] = Mode::HardLight;
    modes[static_cast<std::size_t>(MixBlendMode::SoftLight)] = Mode::SoftLight;
    modes[static_cast<std::size_t>(MixBlendMode::Difference)] = Mode::Difference;
    modes[static_cast<std::size_t>(MixBlendMode::Exclusion)] = Mode::Exclusion;
    modes[static_cast<std::size_t>(MixBlendMode::Hue)] = Mode::Hue;
    modes[static_cast<std::size_t>(MixBlendMode::Saturation)] = Mode::Saturation;
    modes[static_cast<std::size_t>(MixBlendMode::Color)] = Mode::Color;
    modes[static_cast<std::size_t>(MixBlendMode::Luminosity)] = Mode::Luminosity;
    modes[static_cast<std::size_t>(MixBlendMode::PlusLighter)] = Mode::Plus;
    return modes;
  }();
  const auto index = static_cast<std::size_t>(mode);
  return index < kModes.size() ? kModes[index] : Mode::SourceOver;
}

tiny_skia::PixmapPaint RendererTinySkia::makePixmapPaint(const tiny_skia::Pixmap& destination,
                                                         tiny_skia::FilterQuality quality) const {
  tiny_skia::PixmapPaint paint;
  paint.quality = quality;
  // The final snapshot uses high-precision compositing. Intermediate surfaces may take the
  // integer path, where a transparent source must also preserve every destination channel.
  paint.forceHqPipeline = &destination == &frame_;
  return paint;
}

void RendererTinySkia::compositePixmapInto(tiny_skia::Pixmap& destination,
                                           const tiny_skia::Pixmap& pixmap, double opacity,
                                           MixBlendMode blendMode) {
  if (opacity <= 0.0 || pixmap.width() == 0 || pixmap.height() == 0) {
    return;
  }

  tiny_skia::PixmapPaint paint = makePixmapPaint(destination, tiny_skia::FilterQuality::Nearest);
  paint.opacity = NarrowToFloat(opacity);
  paint.blendMode = toTinyBlendMode(blendMode);

  auto destinationView = destination.mutableView();
  tiny_skia::Painter::drawPixmap(destinationView, 0, 0, pixmap.view(), paint);
}

void RendererTinySkia::maybeWarnUnsupportedText() {
  if (!verbose_ || warnedUnsupportedText_) {
    return;
  }

  warnedUnsupportedText_ = true;
  std::cerr << "RendererTinySkia: text rendering is not implemented\n";
}

}  // namespace donner::svg
