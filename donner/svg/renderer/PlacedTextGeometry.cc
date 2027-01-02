#include "donner/svg/renderer/PlacedTextGeometry.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <tuple>

#include "donner/base/MathUtils.h"
#include "donner/base/Utf8.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/renderer/DecorationWorkBudget.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/text/GraphemeBreak.h"
#include "donner/svg/text/TextGlyphCell.h"
#include "donner/svg/text/TextPathWarp.h"

namespace donner::svg {

TextLayoutParams ToTextLayoutParams(const TextParams& params) {
  TextLayoutParams layoutParams;
  layoutParams.fontFamilies = params.fontFamilies;
  layoutParams.fontSize = params.fontSize;
  layoutParams.viewBox = params.viewBox;
  layoutParams.fontMetrics = params.fontMetrics;
  layoutParams.fontSizeAdjust = params.fontSizeAdjust;
  layoutParams.fontWeight = params.fontWeight;
  layoutParams.fontStyle = params.fontStyle;
  layoutParams.fontStretch = params.fontStretch;
  layoutParams.textAnchor = params.textAnchor;
  layoutParams.direction = params.direction;
  layoutParams.bidiOverride = params.bidiOverride;
  layoutParams.bidiPlaintext = params.bidiPlaintext;
  layoutParams.writingMode = params.writingMode;
  layoutParams.letterSpacingPx = params.letterSpacingPx;
  layoutParams.wordSpacingPx = params.wordSpacingPx;
  layoutParams.textLength = params.textLength;
  layoutParams.lengthAdjust = params.lengthAdjust;
  layoutParams.inlineSizePx = params.inlineSizePx;
  layoutParams.textIndentPx = params.textIndentPx;
  layoutParams.lineHeightPx = params.lineHeightPx;
  return layoutParams;
}

namespace {

/// Charge for reading one paint or layer record of a color glyph, in the unit of
/// \ref FontManager::GlyphOutlineComplexity::work.
constexpr std::size_t kDecodeWorkPerColrPaint = 64;

bool IsRunChainUnmasked(std::span<const TextRun> src, std::span<const std::uint8_t> mask,
                        std::size_t chainStart, std::size_t& chainEnd) {
  bool anyUnmasked = chainStart < mask.size() && mask[chainStart] != 0;
  chainEnd = chainStart + 1;
  while (chainEnd < src.size() && src[chainEnd].shapedWithPreviousRun) {
    if (chainEnd < mask.size() && mask[chainEnd] != 0) {
      anyUnmasked = true;
    }
    ++chainEnd;
  }
  return anyUnmasked;
}

std::vector<TextRun> CopyRunsForDrawMask(std::span<const TextRun> src,
                                         std::span<const std::uint8_t> mask) {
  if (mask.empty()) {
    return std::vector<TextRun>(src.begin(), src.end());
  }
  std::vector<TextRun> dst(src.size());
  for (std::size_t chainStart = 0; chainStart < src.size();) {
    std::size_t chainEnd = chainStart + 1;
    const bool keep = IsRunChainUnmasked(src, mask, chainStart, chainEnd);
    for (std::size_t i = chainStart; i < chainEnd; ++i) {
      if (keep) {
        dst[i] = src[i];
      } else {
        dst[i].refused = src[i].refused;
      }
    }
    chainStart = chainEnd;
  }
  return dst;
}

}  // namespace

TextDrawGeometry PrepareTextDrawGeometry(Registry& registry,
                                         const components::ComputedTextComponent& text,
                                         const TextParams& params, TextEngine& textEngine) {
  TextDrawGeometry geometry;
  if (params.preparedTextDraw) {
    geometry.runs = CopyRunsForDrawMask(params.preparedTextDraw->runs, params.spanDrawMask);
    geometry.layoutRefused = params.preparedTextDraw->layoutRefused;
  } else if (params.textRootEntity != entt::null) {
    if (const auto* cached =
            registry.try_get<components::ComputedTextGeometryComponent>(params.textRootEntity)) {
      geometry.runs = CopyRunsForDrawMask(cached->runs, params.spanDrawMask);
      geometry.layoutRefused = cached->layoutRefused;
    }
  }
  if (geometry.runs.empty() && !params.preparedTextDraw) {
    geometry.runs = textEngine.layout(text, ToTextLayoutParams(params), &geometry.layoutRefused);
  }
  geometry.elementBounds = params.preparedTextDraw ? params.preparedTextDraw->elementBounds
                                                   : ComputeTextBounds(textEngine, geometry.runs);
  ClearUnpaintedSpanGlyphs(text, params.spanEffectOwner, geometry.runs);
  return geometry;
}

namespace {

/// Whether \p span has the font size zero, so that nothing of it is drawn. A size that is not
/// resolved yet can be larger.
bool HasFontSizeZero(const components::ComputedTextComponent::TextSpan& span) {
  return span.hasResolvedFontSize && !span.fontSize.hasMathExpr() && span.fontSize.value <= 0.0;
}

/// Whether \p span could leave a mark if its text were laid out.
bool SpanCanLeaveMark(const components::ComputedTextComponent::TextSpan& span) {
  return span.end > span.start && !HasFontSizeZero(span) && !span.hidden && !span.textPathFailed &&
         span.visibility == Visibility::Visible && span.opacity > 0.0;
}

}  // namespace

void RecordRefusedText(RendererInterface& renderer, const TextDrawGeometry& geometry,
                       const components::ComputedTextComponent& text, Entity spanEffectOwner) {
  for (std::size_t i = 0; i < text.spans.size(); ++i) {
    const bool refused =
        geometry.layoutRefused || (i < geometry.runs.size() && geometry.runs[i].refused);
    if (refused && text.spans[i].effectOwner == spanEffectOwner &&
        SpanCanLeaveMark(text.spans[i])) {
      renderer.recordLostContent();
      return;
    }
  }
}

void RecordRefusedDecoration(RendererInterface& renderer, bool refused, bool fillLeavesMark,
                             bool strokeLeavesMark) {
  if (refused && (fillLeavesMark || strokeLeavesMark)) {
    renderer.recordLostContent();
  }
}

Path TransformPath(const Path& path, const Transform2d& destinationFromSource) {
  PathBuilder builder;
  const auto points = path.points();

  for (const Path::Command& command : path.commands()) {
    switch (command.verb) {
      case Path::Verb::MoveTo:
        builder.moveTo(destinationFromSource.transformPosition(points[command.pointIndex]));
        break;
      case Path::Verb::LineTo:
        builder.lineTo(destinationFromSource.transformPosition(points[command.pointIndex]));
        break;
      case Path::Verb::QuadTo:
        builder.quadTo(destinationFromSource.transformPosition(points[command.pointIndex]),
                       destinationFromSource.transformPosition(points[command.pointIndex + 1]));
        break;
      case Path::Verb::CurveTo:
        builder.curveTo(destinationFromSource.transformPosition(points[command.pointIndex]),
                        destinationFromSource.transformPosition(points[command.pointIndex + 1]),
                        destinationFromSource.transformPosition(points[command.pointIndex + 2]));
        break;
      case Path::Verb::ClosePath: builder.closePath(); break;
    }
  }

  return builder.build();
}

Transform2d GlyphPlacementTransform(const TextGlyph& glyph) {
  return Transform2d::Translate(glyph.xPosition, glyph.yPosition);
}

GlyphOutlineAndPlacement UnplacedGlyphOutline(const TextEngine& textEngine, FontHandle font,
                                              const TextGlyph& glyph, float scale) {
  static const FontVariationSettings kDefaultVariations;
  return UnplacedGlyphOutline(textEngine, font, glyph, scale, kDefaultVariations);
}

GlyphOutlineAndPlacement UnplacedGlyphOutline(const TextEngine& textEngine, FontHandle font,
                                              const TextGlyph& glyph, float scale,
                                              const FontVariationSettings& variations) {
  GlyphOutlineAndPlacement result;

  // Position. Computed even for an empty outline so the placement stays a pure
  // function of the glyph's position fields.
  result.glyphFromLocal = GlyphPlacementTransform(glyph);

  if (glyph.glyphIndex == 0) {
    return result;  // `.notdef` -- caller skips.
  }

  // 1. Raw outline at the glyph's effective scale.
  result.outline = textEngine.glyphOutline(font, glyph.glyphIndex, scale * glyph.fontSizeScale,
                                           glyph.allowSyntheticOblique, variations);
  if (result.outline.empty()) {
    return result;  // No vector outline (e.g. bitmap-only) -- caller handles.
  }

  // 2. Stretch the raw outline (lengthAdjust=spacingAndGlyphs), matching
  //    tiny-skia: the stretch is baked into the outline *before* placement, so
  //    when a per-glyph rotation is present the stretch axes follow the glyph,
  //    not the post-rotation frame.
  if (glyph.stretchScaleX != 1.0f || glyph.stretchScaleY != 1.0f) {
    result.outline =
        TransformPath(result.outline, Transform2d::Scale(glyph.stretchScaleX, glyph.stretchScaleY));
  }

  // 3. Rotation, baked into the OUTLINE rather than left in the placement.
  //
  //    A renderer that keeps this outline and carries `glyphFromLocal` as a
  //    draw transform is choosing the coordinate space its rasteriser works in.
  //    Leaving a rotation in that transform tilts the outline's own space
  //    against the pixel grid, and a rasteriser that evaluates coverage with
  //    per-axis pixel footprints then measures a rotated glyph through a
  //    coarser footprint than an upright one - visibly softer edges on
  //    `rotate` and on `textPath`, which rotates every glyph. Baking it here
  //    keeps that space axis-aligned, and the rotation stays part of the
  //    glyph's identity so one angle costs one cached outline.
  if (glyph.rotateDegrees != 0.0) {
    result.outline = TransformPath(
        result.outline,
        Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kPi / 180.0));
  }

  return result;
}

Path WarpGlyphOutline(const Path& outline, const StretchedTextPath& mapping, const TextGlyph& glyph,
                      double tolerance) {
  return WarpTextPathOutline(outline, mapping, glyph, tolerance);
}

namespace {

/// Largest singular value of the linear part of \p deviceFromLocal, ignoring translation. The
/// default renderer must not depend on Geode packages, so this does not share Geode's tolerance
/// helper.
double LinearMaxScale(const Transform2d& deviceFromLocal) {
  const double a = deviceFromLocal.data[0];
  const double b = deviceFromLocal.data[1];
  const double c = deviceFromLocal.data[2];
  const double d = deviceFromLocal.data[3];
  const double col0 = a * a + b * b;
  const double col1 = c * c + d * d;
  const double cross = a * c + b * d;
  const double diff = col0 - col1;
  const double sigmaSquared = 0.5 * (col0 + col1 + std::sqrt(diff * diff + 4.0 * cross * cross));
  return sigmaSquared > 0.0 ? std::sqrt(sigmaSquared) : 0.0;
}

}  // namespace

double TextWarpToleranceFor(const Transform2d& deviceFromLocal) {
  constexpr double kDeviceTolerance = 0.1;
  constexpr double kMinTolerance = 1e-4;
  // The largest singular value is at least the largest coefficient magnitude, so a coefficient
  // this large already reaches the minimum. Rejecting it here also keeps `LinearMaxScale` from
  // squaring a huge coefficient to infinity, or a non-finite one to NaN, which it reports as zero
  // scale.
  for (int i = 0; i < 4; ++i) {
    if (!(std::abs(deviceFromLocal.data[i]) < kDeviceTolerance / kMinTolerance)) {
      return kMinTolerance;
    }
  }
  // The largest singular value of the linear part bounds how far any local error can move in
  // device space; translation does not magnify it.
  const double scale = LinearMaxScale(deviceFromLocal);
  return std::clamp(kDeviceTolerance / std::max(scale, 1.0), kMinTolerance,
                    Path::kLocalFlattenTolerance);
}

Path PlacedGlyphOutline(const TextEngine& textEngine, FontHandle font, const TextRun& run,
                        const TextGlyph& glyph, float scale, double warpTolerance) {
  if (glyph.glyphIndex == 0) {
    return Path();  // `.notdef` -- caller skips.
  }

  // Deliberately NOT built from `UnplacedGlyphOutline`: this composes the
  // placement into ONE affine and transforms the outline once, and the CPU
  // backend's golden images are pinned to that exact arithmetic. Splitting it
  // into a rotate pass and a translate pass is the same mapping but not the
  // same rounding.
  Path glyphPath = textEngine.glyphOutline(font, glyph.glyphIndex, scale * glyph.fontSizeScale,
                                           glyph.allowSyntheticOblique, run.fontVariationSettings);
  if (glyphPath.empty()) {
    return glyphPath;  // No vector outline (e.g. bitmap-only) -- caller handles.
  }

  if (glyph.stretchScaleX != 1.0f || glyph.stretchScaleY != 1.0f) {
    glyphPath =
        TransformPath(glyphPath, Transform2d::Scale(glyph.stretchScaleX, glyph.stretchScaleY));
  }

  if (run.stretchedTextPath && glyph.textPathOrigin) {
    const double localRotation = glyph.textPathLocalRotateDegrees.value_or(0.0);
    if (localRotation != 0.0) {
      glyphPath = TransformPath(
          glyphPath, Transform2d::Rotate(localRotation * MathConstants<double>::kPi / 180.0));
    }
    return WarpGlyphOutline(glyphPath, *run.stretchedTextPath, glyph, warpTolerance);
  }

  // Translate to the baseline origin and rotate about it, as one transform.
  Transform2d glyphFromLocal = Transform2d::Translate(glyph.xPosition, glyph.yPosition);
  if (glyph.rotateDegrees != 0.0) {
    glyphFromLocal = Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kPi / 180.0) *
                     glyphFromLocal;
  }

  return TransformPath(glyphPath, glyphFromLocal);
}

bool CanRenderTextRun(bool isBitmapFont, float scale) {
  return isBitmapFont || scale != 0.0f;
}

std::optional<TextBackend::BitmapGlyph> AdmitBitmapGlyph(TextEngine& textEngine, FontHandle font,
                                                         int glyphIndex, float scale,
                                                         RendererTextMaterializationBudget& budget,
                                                         bool& rejected) {
  const auto metrics = textEngine.bitmapGlyphMetrics(font, glyphIndex, scale);
  if (!metrics) {
    return std::nullopt;
  }
  const std::size_t bytes = metrics->rgbaBytes;
  if (bytes > std::numeric_limits<std::size_t>::max() / 2u ||
      !budget.reserve({.bytes = bytes * 2u})) {
    rejected = true;
    return std::nullopt;
  }
  auto bitmap = textEngine.bitmapGlyph(font, glyphIndex, scale, *metrics, bytes);
  if (bitmap && !budget.reserve({.uniqueOutlines = 1})) {
    rejected = true;
    return std::nullopt;
  }
  textEngine.recordBitmapGlyphDecodeResult(
      *metrics, bitmap ? TextEngine::BitmapGlyphDecodeResult::Decoded
                       : TextEngine::BitmapGlyphDecodeResult::Unavailable);
  return bitmap;
}

std::optional<std::vector<ColrGlyphLayer>> ColrGlyphReader::read(
    const FontManager& fontManager, FontHandle font, int glyphIndex,
    RendererTextMaterializationBudget& budget, bool& rejected) {
  // INVARIANT: The renderers go on to the next text after the frame's limit has ended, so nothing
  // may be read then.
  rejected = budget.rejected();
  if (rejected) {
    return std::nullopt;
  }
  const auto key = std::pair(font.entity(), glyphIndex);
  if (refused_.contains(key)) {
    return std::nullopt;
  }
  std::size_t paintsRead = 0;
  auto layers = QueryColrGlyphLayers(fontManager, font, glyphIndex, &paintsRead);
  if (paintsRead == 0) {
    return layers;
  }
  if (!budget.reserve({.decodeWork = paintsRead * kDecodeWorkPerColrPaint})) {
    rejected = true;
    return std::nullopt;
  }
  if (!layers) {
    refused_.insert(key);
  }
  return layers;
}

GlyphFaceScale ResolveGlyphFace(const TextEngine& textEngine, const TextRun& run,
                                const TextGlyph& glyph, float runScale, bool runBitmapOnly) {
  if (!glyph.font) {
    return {run.font, runScale, runBitmapOnly};
  }
  return {glyph.font, textEngine.scaleForPixelHeight(glyph.font, run.usedFontSizePx),
          textEngine.isBitmapOnly(glyph.font)};
}

void ClearUnpaintedSpanGlyphs(const components::ComputedTextComponent& text,
                              entt::entity spanEffectOwner, std::vector<TextRun>& runs) {
  const size_t count = std::min(runs.size(), text.spans.size());
  for (size_t runIndex = 0; runIndex < count; ++runIndex) {
    const auto& span = text.spans[runIndex];
    if (span.visibility != Visibility::Visible || span.effectOwner != spanEffectOwner) {
      runs[runIndex].glyphs.clear();
    }
  }
}

Box2d ComputeTextBounds(const TextEngine& textEngine, const std::vector<TextRun>& runs) {
  double minX = std::numeric_limits<double>::max();
  double minY = std::numeric_limits<double>::max();
  double maxX = std::numeric_limits<double>::lowest();
  double maxY = std::numeric_limits<double>::lowest();

  for (size_t runIdx = 0; runIdx < runs.size(); ++runIdx) {
    const auto& run = runs[runIdx];

    const float runFontSizePx = run.usedFontSizePx;

    const float runScale =
        run.font ? textEngine.scaleForPixelHeight(run.font, runFontSizePx) : 0.0f;
    double emTop = static_cast<double>(runFontSizePx);
    double emBottom = 0.0;
    if (run.font && runScale > 0.0f) {
      const FontVMetrics metrics = textEngine.fontVMetrics(run.font);
      emTop = static_cast<double>(metrics.ascent) * runScale;
      emBottom = -static_cast<double>(metrics.descent) * runScale;
    }

    for (const auto& glyph : run.glyphs) {
      if (glyph.glyphIndex == 0) {
        continue;
      }
      const auto bounds = PlacedGlyphCellBounds(run, glyph, emTop, emBottom);
      if (!bounds) {
        continue;
      }
      minX = std::min(minX, bounds->topLeft.x);
      maxX = std::max(maxX, bounds->bottomRight.x);
      minY = std::min(minY, bounds->topLeft.y);
      maxY = std::max(maxY, bounds->bottomRight.y);
    }
  }

  if (minX < maxX && minY < maxY) {
    return Box2d({minX, minY}, {maxX, maxY});
  }
  return Box2d();
}

namespace {
struct DecorationMetrics {
  double ascent = 0;
  double descent = 0;
  double central = 0;  ///< Height of the line's baseline above the alphabetic baseline.
  double underlinePosition = 0;
  double underlineWidth = 0;
  double strikePosition = 0;
  double strikeWidth = 0;
  double automaticWidth = 0;
};

DecorationMetrics GetDecorationMetrics(const TextRun& run,
                                       const components::TextDecorationOrigin& origin,
                                       float fontSize, const TextEngine& engine) {
  const auto font = origin.font.value_or(ResolvedTextFont{run.font, fontSize});
  const double scale = engine.scaleForPixelHeight(font.font, font.usedSizePx);
  const double emScale = engine.scaleForEmToPixels(font.font, font.usedSizePx);
  const auto metrics = engine.fontVMetrics(font.font);
  DecorationMetrics result;
  result.ascent = static_cast<double>(metrics.ascent) * scale;
  result.descent = static_cast<double>(metrics.descent) * scale;
  // INVARIANT: `sideways-*` layout sets glyphs on the alphabetic baseline, not the central one.
  result.central = isSidewaysWritingMode(run.writingMode) ? 0.0
                   : metrics.centralBaseline              ? *metrics.centralBaseline * scale
                                                          : (result.ascent + result.descent) * 0.5;
  if (const auto underline = engine.underlineMetrics(font.font)) {
    result.underlinePosition = -underline->position * emScale;
    result.underlineWidth = underline->thickness * emScale;
  }
  if (const auto strike = engine.strikeoutMetrics(font.font)) {
    result.strikePosition = -strike->position * emScale;
    result.strikeWidth = strike->thickness * emScale;
  }
  result.automaticWidth =
      result.underlineWidth > 0 ? result.underlineWidth : (result.ascent - result.descent) / 18.0;
  return result;
}

bool DecorationGlyphVisible(const TextGlyph& glyph) {
  return glyph.glyphIndex != 0 && glyph.xAdvance > 0;
}

bool ValidDecorationCoordinate(double value) {
  return std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max() / 4.0;
}

bool AppendDecorationRect(PathBuilder& builder, double left, double top, double right,
                          double bottom) {
  const std::array<double, 4> values = {left, top, right, bottom};
  if (!(right > left && bottom > top) ||
      !std::all_of(values.begin(), values.end(), ValidDecorationCoordinate)) {
    return false;
  }
  builder.moveTo({left, top})
      .lineTo({right, top})
      .lineTo({right, bottom})
      .lineTo({left, bottom})
      .closePath();
  return true;
}

/// Bound on the count of dash, dot or half-wave elements in one segment, which keeps the integer
/// element counts in range. A count at the bound has more points than the work allowance of a draw,
/// so the allowance refuses it.
constexpr double kMaximumStyledDecorationElements =
    static_cast<double>(Path::kMaximumGeometryQueryWork);

/// Number of dashes, dots or half-waves a styled segment draws; 1 for solid and double lines.
double StyledElementCount(TextDecorationStyle style, double length, double width) {
  switch (style) {
    case TextDecorationStyle::Solid:
    case TextDecorationStyle::Double: return 1;
    // Dashes three thicknesses long, starting every five.
    case TextDecorationStyle::Dashed: return std::ceil(length / (5 * width));
    // Round dots of diameter `width`, one every two thicknesses; at least one dot.
    case TextDecorationStyle::Dotted: return std::max(1.0, std::floor((length / width + 1) / 2));
    // Half-waves near 2 * width long that exactly divide the segment.
    case TextDecorationStyle::Wavy: return std::max(1.0, std::round(length / (2 * width)));
  }
  UTILS_UNREACHABLE();
}

/// \ref StyledElementCount up to \ref kMaximumStyledDecorationElements.
double BoundedStyledElementCount(TextDecorationStyle style, double length, double width) {
  return std::min(StyledElementCount(style, length, width), kMaximumStyledDecorationElements);
}

/// Points \ref AppendStyledDecoration adds for one segment, or 0 when it draws nothing. Callers
/// size their bounded builders and charge the shared work allowance with this count.
/// A rectangle has four points, and a circle has a start point and four cubic segments. A wavy line
/// has two edges of quadratic half-waves, the start point and the joining line.
std::size_t StyledDecorationPoints(TextDecorationStyle style, double length, double width) {
  if (!(length > 0 && width > 0) || !std::isfinite(length) || !std::isfinite(width)) {
    return 0;
  }
  constexpr std::size_t kRectPoints = 4;
  constexpr std::size_t kCirclePoints = 13;
  const auto elements = static_cast<std::size_t>(BoundedStyledElementCount(style, length, width));
  switch (style) {
    case TextDecorationStyle::Solid: return kRectPoints;
    case TextDecorationStyle::Double: return 2 * kRectPoints;
    case TextDecorationStyle::Dashed: return elements * kRectPoints;
    case TextDecorationStyle::Dotted: return elements * kCirclePoints;
    case TextDecorationStyle::Wavy: return 2 + 4 * elements;
  }
  UTILS_UNREACHABLE();
}

/// Charge `points` against the shared work allowance; exhaust it and refuse when it is too small.
bool ChargeDecorationWork(std::size_t points, std::size_t& remainingWork) {
  if (points > remainingWork) {
    remainingWork = 0;
    return false;
  }
  remainingWork -= points;
  return true;
}

/// Two bands of thickness `width` with a gap of `width`: the second lies along
/// `outwardSign` away from the text, and a line-through straddles its solid position.
bool AppendDoubleDecoration(PathBuilder& builder, TextDecoration line, double left, double top,
                            double right, double width, double outwardSign) {
  double first = top;
  double second = top + outwardSign * 2 * width;
  if (line == TextDecoration::LineThrough) {
    first = top - width;
    second = top + width;
  }
  const bool appendedFirst = AppendDecorationRect(builder, left, first, right, first + width);
  const bool appendedSecond = AppendDecorationRect(builder, left, second, right, second + width);
  return appendedFirst || appendedSecond;
}

/// `count` dashes three thicknesses long, starting every five; the last dash ends at `right`. The
/// position is computed from the index rather than accumulated, so a period below the coordinate
/// precision cannot stall the loop or exceed the counted points.
bool AppendDashedDecoration(PathBuilder& builder, double left, double top, double right,
                            double width, int count) {
  bool appended = false;
  for (int i = 0; i < count; ++i) {
    const double x = left + 5 * width * i;
    appended |= AppendDecorationRect(builder, x, top, std::min(x + 3 * width, right), top + width);
  }
  return appended;
}

/// `count` round dots of diameter `width`, one every two thicknesses.
bool AppendDottedDecoration(PathBuilder& builder, double left, double top, double width,
                            int count) {
  const double radius = width / 2;
  for (int i = 0; i < count; ++i) {
    builder.addCircle({left + radius + 2 * width * i, top + radius}, radius);
  }
  return true;
}

/// A band of thickness `width` between two copies of the same wave, built from `halfWaves`
/// quadratic half-waves of amplitude `width` that exactly divide [left, right], so the wave starts
/// and ends on its center line.
bool AppendWavyDecoration(PathBuilder& builder, double left, double top, double right, double width,
                          int halfWaves) {
  const double half = (right - left) / halfWaves;
  const double lower = top + width;
  const auto control = [&](int index, double base) {
    // Even half-waves bulge toward -y and odd ones toward +y. A quadratic curve reaches half of
    // its control offset, so the control sits at twice the amplitude.
    const double direction = index % 2 == 0 ? -1.0 : 1.0;
    return Vector2d(left + half * (index + 0.5), base + direction * 2 * width);
  };
  builder.moveTo({left, top});
  for (int i = 0; i < halfWaves; ++i) {
    builder.quadTo(control(i, top), {left + half * (i + 1), top});
  }
  builder.lineTo({right, lower});
  for (int i = halfWaves - 1; i >= 0; --i) {
    builder.quadTo(control(i, lower), {left + half * i, lower});
  }
  builder.closePath();
  return true;
}

/**
 * Append one decoration line in segment coordinates. The solid band spans x in [left, right] and y
 * in [top, top + width]; the other styles derive their geometry from that band as documented on
 * \ref TextDecorationStyle.
 */
bool AppendStyledDecoration(PathBuilder& builder, TextDecorationStyle style, TextDecoration line,
                            double left, double top, double right, double width,
                            double doubleOutwardSign) {
  const std::array<double, 4> extents = {left, right, top - 2 * width, top + 3 * width};
  if (StyledDecorationPoints(style, right - left, width) == 0 ||
      !std::all_of(extents.begin(), extents.end(), ValidDecorationCoordinate)) {
    return false;
  }
  const int count = static_cast<int>(BoundedStyledElementCount(style, right - left, width));
  switch (style) {
    case TextDecorationStyle::Solid:
      return AppendDecorationRect(builder, left, top, right, top + width);
    case TextDecorationStyle::Double:
      return AppendDoubleDecoration(builder, line, left, top, right, width, doubleOutwardSign);
    case TextDecorationStyle::Dashed:
      return AppendDashedDecoration(builder, left, top, right, width, count);
    case TextDecorationStyle::Dotted:
      return AppendDottedDecoration(builder, left, top, width, count);
    case TextDecorationStyle::Wavy:
      return AppendWavyDecoration(builder, left, top, right, width, count);
  }
  UTILS_UNREACHABLE();
}

/// Returns the end of the decoration of a glyph of horizontal text, in the x coordinate that the
/// glyph would have without its rotation: the end of its advance, or the x coordinate of the next
/// glyph if that is less.
///
/// The latter is where the next glyph starts only if both are on one horizontal baseline, as kerned
/// glyphs are. The band of a glyph that `rotate` turns runs along its turned advance, but the
/// distance to the next glyph is still measured along x. So it can end too early.
double DecorationEnd(const TextRun& run, std::size_t index) {
  const double start = run.glyphs[index].xPosition;
  const double end = start + run.glyphs[index].xAdvance;
  for (std::size_t next = index + 1; next < run.glyphs.size(); ++next) {
    const TextGlyph& glyph = run.glyphs[next];
    // INVARIANT: The place of a new line or text chunk says nothing about the glyph before it.
    if (glyph.startsLine || glyph.startsTextChunk) {
      return end;
    }
    if (DecorationGlyphVisible(glyph)) {
      return glyph.xPosition > start ? std::min(end, glyph.xPosition) : end;
    }
  }
  return end;
}

double DecorationOffset(TextDecoration line, const DecorationMetrics& metrics) {
  if (line == TextDecoration::Underline) {
    return metrics.underlinePosition != 0 ? metrics.underlinePosition : -metrics.descent * 0.4;
  }
  if (line == TextDecoration::Overline) {
    return -metrics.ascent;
  }
  return metrics.strikePosition != 0 ? metrics.strikePosition : -metrics.ascent * 0.35;
}

double MultipleDecorationAdjustment(TextDecoration line, TextDecoration lines,
                                    std::size_t originCount, double width) {
  const int count = static_cast<int>(hasFlag(lines, TextDecoration::Underline)) +
                    static_cast<int>(hasFlag(lines, TextDecoration::Overline)) +
                    static_cast<int>(hasFlag(lines, TextDecoration::LineThrough));
  if (originCount != 1 || count <= 1) {
    return 0;
  }
  return line == TextDecoration::Overline      ? width * 1.5
         : line == TextDecoration::LineThrough ? -width
                                               : 0;
}
struct DecorationBand {
  TextDecoration line;
  TextDecorationStyle style;
  TextDecoration lines;
  TextDecorationThickness thickness;
  std::size_t originCount;
  double automatic;
  double underline;
  double offset;
  WritingMode writingMode = WritingMode::HorizontalTb;
  double ascent = 0;
  double descent = 0;
  TextUnderlineOffset underlineOffset;
  TextUnderlinePosition underlinePosition = TextUnderlinePosition::Auto;
};

bool VerticalUnderlineSideLeft(TextUnderlinePosition position, WritingMode mode) {
  if (hasFlag(position, TextUnderlinePosition::Left)) {
    return true;
  }
  if (hasFlag(position, TextUnderlinePosition::Right)) {
    return false;
  }
  // SPEC: CSS Text Decoration 3 section 2.4 maps vertical `under` to left in `*-rl` and right in
  // `*-lr`.
  return mode == WritingMode::VerticalRl || mode == WritingMode::SidewaysRl;
}

constexpr TextUnderlinePosition kVerticalUnderlineFlags =
    TextUnderlinePosition::Left | TextUnderlinePosition::Right | TextUnderlinePosition::Under;

double ResolveVerticalBandSide(bool positiveBandSide, double ascent, double descent, double width,
                               double extraOffset) {
  return positiveBandSide ? -descent + width / 2.0 + extraOffset
                          : -ascent - width / 2.0 - extraOffset;
}

double ResolveAutoOrFromFontUnderlineOffset(const DecorationBand& band, double width,
                                            bool hasExplicitOffset, double extraOffset) {
  if (!hasExplicitOffset || hasFlag(band.underlinePosition, TextUnderlinePosition::FromFont)) {
    return band.offset + extraOffset;
  }
  // SPEC: CSS Text Decoration 4 section 2.8.1 sets the zero position for `auto` at the
  // alphabetic baseline with thickness extending outward.
  return width / 2.0 + extraOffset;
}

double ResolveUnderlineOffset(const DecorationBand& band, double width) {
  const bool hasExplicitOffset = band.underlineOffset.kind == TextUnderlineOffset::Kind::Length &&
                                 std::isfinite(band.underlineOffset.value.value);
  const double extraOffset = hasExplicitOffset ? band.underlineOffset.value.value : 0.0;
  if (!isVertical(band.writingMode)) {
    if (hasFlag(band.underlinePosition, TextUnderlinePosition::Under)) {
      return -band.descent + width / 2.0 + extraOffset;
    }
    return ResolveAutoOrFromFontUnderlineOffset(band, width, hasExplicitOffset, extraOffset);
  }
  if (!hasFlag(band.underlinePosition, kVerticalUnderlineFlags)) {
    return ResolveAutoOrFromFontUnderlineOffset(band, width, hasExplicitOffset, extraOffset);
  }
  const bool sideLeft = VerticalUnderlineSideLeft(band.underlinePosition, band.writingMode);
  const bool positiveBandSide = band.writingMode == WritingMode::SidewaysLr ? !sideLeft : sideLeft;
  return ResolveVerticalBandSide(positiveBandSide, band.ascent, band.descent, width, extraOffset);
}

double ResolveOverlineOffset(const DecorationBand& band, double width) {
  // SPEC: CSS Text Decoration 3 section 2.5 swaps overline to the opposite side when vertical
  // text-underline-position relocates underline.
  if (!isVertical(band.writingMode) || !hasFlag(band.underlinePosition, kVerticalUnderlineFlags)) {
    return band.offset;
  }
  const bool sideLeft = VerticalUnderlineSideLeft(band.underlinePosition, band.writingMode);
  const bool underlinePositiveSide =
      band.writingMode == WritingMode::SidewaysLr ? !sideLeft : sideLeft;
  return ResolveVerticalBandSide(!underlinePositiveSide, band.ascent, band.descent, width, 0.0);
}

double ResolveDoubleOutwardSign(const DecorationBand& band) {
  if (band.line == TextDecoration::LineThrough) {
    return 0.0;
  }
  if (!isVertical(band.writingMode) || !hasFlag(band.underlinePosition, kVerticalUnderlineFlags)) {
    return band.line == TextDecoration::Overline ? -1.0 : 1.0;
  }
  const bool sideLeft = VerticalUnderlineSideLeft(band.underlinePosition, band.writingMode);
  const bool underlinePositiveSide =
      band.writingMode == WritingMode::SidewaysLr ? !sideLeft : sideLeft;
  const bool bandPositiveSide =
      band.line == TextDecoration::Underline ? underlinePositiveSide : !underlinePositiveSide;
  return bandPositiveSide ? 1.0 : -1.0;
}

std::pair<double, double> ResolveDecorationBand(const DecorationBand& band,
                                                const Transform2d& deviceFromSegment) {
  const double baselineLength = std::hypot(deviceFromSegment.data[0], deviceFromSegment.data[1]);
  double scale = 0;
  if (baselineLength > 0 && std::isfinite(baselineLength)) {
    // Only the normal's perpendicular component separates the transformed parallel edges.
    scale = std::abs((deviceFromSegment.data[0] / baselineLength) * deviceFromSegment.data[3] -
                     (deviceFromSegment.data[1] / baselineLength) * deviceFromSegment.data[2]);
  }
  const double width =
      ResolveDecorationThickness(band.thickness, band.automatic, band.underline, scale);
  const double offset = band.line == TextDecoration::Underline ? ResolveUnderlineOffset(band, width)
                        : band.line == TextDecoration::Overline ? ResolveOverlineOffset(band, width)
                                                                : band.offset;
  return {offset - width / 2 +
              MultipleDecorationAdjustment(band.line, band.lines, band.originCount, width),
          width};
}

/// Emits the line \p band of \p run.
/// @return Whether \p remainingWork refused a part.
bool EmitVerticalPathDecoration(const TextRun& run, const DecorationBand& band, double central,
                                const Transform2d& deviceFromLocal, std::size_t& remainingWork,
                                const std::function<void(const Path&)>& emit) {
  for (const auto& glyph : run.glyphs) {
    if (!DecorationGlyphVisible(glyph)) {
      continue;
    }
    // INVARIANT: Upright vertical textPath glyphs carry a -90 deg orientation turn in
    // rotateDegrees; sideways glyphs already align with the path tangent. Undo the upright turn to
    // recover the path-tangent frame.
    const double segmentRotationDeg = glyph.rotateDegrees + (glyph.sideways ? 0.0 : 90.0);
    const double segmentRotationRad = segmentRotationDeg * MathConstants<double>::kDegToRad;
    const double cosA = std::cos(segmentRotationRad);
    const double sinA = std::sin(segmentRotationRad);
    const double inlineOffset = glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
    const double crossOffset = glyph.verticalCrossOffset;
    // INVARIANT: PlaceTextPathClusters placed the glyph at
    // origin + Rotate(angle) * (inlineOffset, -crossOffset - verticalBaselineOffset).
    // Subtract the intrinsic glyph offsets to land on the glyph's central baseline along the path.
    const double originX = glyph.xPosition - (inlineOffset * cosA + crossOffset * sinA);
    const double originY = glyph.yPosition - (inlineOffset * sinA - crossOffset * cosA);
    // INVARIANT: Shift by +central along the local normal so band.offset (measured from the
    // alphabetic baseline) places overline/underline/line-through at the same offsets from the
    // central baseline as flat vertical text.
    const Transform2d localFromSegment = Transform2d::Translate(0.0, central) *
                                         Transform2d::Rotate(segmentRotationRad) *
                                         Transform2d::Translate(originX, originY);
    const auto [top, width] = ResolveDecorationBand(band, localFromSegment * deviceFromLocal);
    const double length = glyph.xAdvance;
    const std::size_t points = StyledDecorationPoints(band.style, length, width);
    if (points == 0) {
      continue;
    }
    if (!ChargeDecorationWork(points, remainingWork)) {
      return true;
    }
    PathBuilder builder(points);
    if (!AppendStyledDecoration(builder, band.style, band.line, 0, top, length, width,
                                ResolveDoubleOutwardSign(band))) {
      continue;
    }
    const Path path = builder.build().transformed(localFromSegment);
    if (std::all_of(path.points().begin(), path.points().end(), [](const Vector2d& point) {
          return ValidDecorationCoordinate(point.x) && ValidDecorationCoordinate(point.y);
        })) {
      emit(path);
    }
  }
  return false;
}

/// Emits the line \p band of \p run.
/// @return Whether \p remainingWork refused a part.
bool EmitRotatedDecoration(const TextRun& run, const DecorationBand& band,
                           const Transform2d& deviceFromLocal, std::size_t& remainingWork,
                           const std::function<void(const Path&)>& emit) {
  for (std::size_t index = 0; index < run.glyphs.size(); ++index) {
    const auto& glyph = run.glyphs[index];
    if (!DecorationGlyphVisible(glyph)) {
      continue;
    }
    Transform2d localFromSegment = Transform2d::Translate(glyph.xPosition, glyph.yPosition);
    if (glyph.rotateDegrees != 0) {
      localFromSegment =
          Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kPi / 180.0) *
          localFromSegment;
    }
    const auto [top, width] = ResolveDecorationBand(band, localFromSegment * deviceFromLocal);
    const double length = DecorationEnd(run, index) - glyph.xPosition;
    const std::size_t points = StyledDecorationPoints(band.style, length, width);
    if (points == 0) {
      continue;
    }
    if (!ChargeDecorationWork(points, remainingWork)) {
      return true;
    }
    PathBuilder builder(points);
    if (!AppendStyledDecoration(builder, band.style, band.line, 0, top, length, width,
                                ResolveDoubleOutwardSign(band))) {
      continue;
    }
    const Path path = builder.build().transformed(localFromSegment);
    if (std::all_of(path.points().begin(), path.points().end(), [](const Vector2d& point) {
          return ValidDecorationCoordinate(point.x) && ValidDecorationCoordinate(point.y);
        })) {
      emit(path);
    }
  }
  return false;
}

/// A glyph of a run in visual order.
struct VisualDecorationGlyph {
  const TextGlyph* glyph;
  std::size_t chunk;  //!< Text chunk of the glyph, counted within its run.
};

/// Orders source-span glyph references after admitting the sort and temporary reference storage.
std::optional<std::vector<VisualDecorationGlyph>> VisualDecorationGlyphs(
    const TextRun& run, std::size_t& remainingWork) {
  const bool visual = std::any_of(run.glyphs.begin(), run.glyphs.end(),
                                  [](const auto& glyph) { return glyph.visualOrder.has_value(); });
  std::vector<VisualDecorationGlyph> result;
  if (!visual) {
    return result;
  }
  const size_t count = run.glyphs.size();
  const size_t perGlyph = std::bit_width(count) + 1;
  if (count > remainingWork / perGlyph) {
    remainingWork = 0;
    return std::nullopt;
  }
  if (!ChargeDecorationWork(count * perGlyph, remainingWork)) {
    return std::nullopt;
  }
  result.reserve(count);
  std::size_t chunk = 0;
  for (const auto& glyph : run.glyphs) {
    chunk += glyph.startsTextChunk ? 1 : 0;
    result.push_back({&glyph, chunk});
  }
  std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    return a.glyph->visualOrder.value_or(std::numeric_limits<uint32_t>::max()) <
           b.glyph->visualOrder.value_or(std::numeric_limits<uint32_t>::max());
  });
  return result;
}

/// Calls `visit(glyph, chunk)` for each glyph of \p run, with the text chunk of the glyph counted
/// within the run.
///
/// @param run Run to visit.
/// @param visual Glyphs of the run in visual order, or nothing to visit them in storage order.
/// @param visit Function to call.
template <typename Fn>
void ForEachDecorationGlyph(const TextRun& run, std::span<const VisualDecorationGlyph> visual,
                            const Fn& visit) {
  if (!visual.empty()) {
    for (const VisualDecorationGlyph& item : visual) {
      visit(*item.glyph, item.chunk);
    }
    return;
  }
  // INVARIANT: The first glyph of a chunk can be one that has no decoration, so every glyph counts.
  std::size_t chunk = 0;
  for (const TextGlyph& glyph : run.glyphs) {
    chunk += glyph.startsTextChunk ? 1 : 0;
    visit(glyph, chunk);
  }
}

/// Widest gap between two text chunks that a decoration crosses, in font sizes. It is twice a usual
/// word space, so tracked letters and justified words stay on one line but table columns do not.
constexpr double kMaximumDecorationGapEm = 0.5;

struct StraightDecorationSegment {
  double maximumChunkGap = 0;  //!< Widest gap to another text chunk that a segment crosses.
  std::optional<uint32_t> previousOrder;
  std::size_t chunk = 0;      //!< Text chunk of the last glyph of the segment.
  std::size_t nextChunk = 0;  //!< Text chunk of the next glyph.
  bool active = false;
  double left = 0;
  double right = 0;
  double baseline = 0;
  double rotation = 0;

  template <typename Fn>
  void flush(const Fn& segment) {
    if (active) {
      segment(left, baseline, right);
    }
    active = false;
  }

  /// Whether a glyph from \p start to \p end is in another text chunk with a wide gap before it.
  /// The gap can be on either side, because right-to-left chunks follow each other to the left.
  bool leavesChunk(double start, double end) const {
    return nextChunk != chunk && std::max(start - right, left - end) > maximumChunkGap;
  }

  bool consecutive(const TextGlyph& glyph) const {
    return previousOrder && glyph.visualOrder &&
           *previousOrder < std::numeric_limits<uint32_t>::max() &&
           *glyph.visualOrder == *previousOrder + 1;
  }

  /// Whether \p glyph is on the baseline of the segment and turned as much as the segment.
  bool sharesBaseline(const TextGlyph& glyph) const {
    return std::abs(glyph.yPosition - baseline) < 1e-6 &&
           std::abs(glyph.rotateDegrees - rotation) < 1e-6;
  }

  /// Ends the segment where `dx` opens a gap before \p glyph, and starts another one at the glyph.
  /// The segment then covers the letter and word spacing before the gap. \p glyph can be one that
  /// has no decoration. Then the new segment stays empty until \ref add extends it.
  template <typename Fn>
  void openGap(const TextGlyph& glyph, const Fn& segment) {
    if (glyph.dxBefore <= 0 || !active || nextChunk != chunk || !sharesBaseline(glyph)) {
      return;
    }
    right = std::max(right, glyph.xPosition - glyph.horizontalPenOffset.x - glyph.dxBefore);
    if (glyph.xPosition - right < 1e-6) {
      return;
    }
    flush(segment);
    left = glyph.xPosition;
    right = glyph.xPosition;
    active = true;
  }

  /// Shortens the segment by a negative `dx` of the next glyph \p glyph on a curve, where the glyph
  /// gets a segment of its own. Without this, the two would overlap, which shows with opacity.
  void trimOverlap(const TextGlyph& glyph) {
    const double end = right + glyph.dxBefore;
    if (glyph.dxBefore < 0 && std::abs(glyph.rotateDegrees - rotation) >= 1e-6 && end > left) {
      right = end;
    }
  }

  template <typename Fn>
  void add(const TextGlyph& glyph, const Fn& segment) {
    add(glyph, glyph.xPosition + glyph.xAdvance, segment);
  }

  /// Extends the segment over \p glyph up to \p end, or starts another one.
  template <typename Fn>
  void add(const TextGlyph& glyph, double end, const Fn& segment) {
    if (active && (!sharesBaseline(glyph) || leavesChunk(glyph.xPosition, end))) {
      flush(segment);
    }
    chunk = nextChunk;
    if (!active) {
      left = glyph.xPosition;
      right = end;
      baseline = glyph.yPosition;
      rotation = glyph.rotateDegrees;
      active = true;
      return;
    }
    left = std::min(left, glyph.xPosition);
    right = std::max(right, end);
  }

  /// Ends the segment if \p glyph does not follow the last glyph in visual order.
  template <typename Fn>
  void follow(const TextGlyph& glyph, const Fn& segment) {
    if (!consecutive(glyph)) {
      flush(segment);
    }
    previousOrder = glyph.visualOrder;
  }

  template <typename Fn>
  void advance(const TextGlyph& glyph, const Fn& segment) {
    follow(glyph, segment);
    if (DecorationGlyphVisible(glyph)) {
      add(glyph, segment);
    }
  }
};

/// Resolve decoration extents in a horizontal frame whose quarter turn restores vertical layout.
TextGlyph VerticalDecorationGlyph(WritingMode mode, TextGlyph glyph, double central) {
  if (mode == WritingMode::SidewaysLr) {
    TurnGlyphHalfway(glyph, 180.0);
  }
  TextGlyph result = glyph;
  result.xPosition =
      glyph.yPosition - glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
  result.yPosition = central - (glyph.xPosition - glyph.verticalCrossOffset);
  result.xAdvance = glyph.yAdvance;
  result.yAdvance = 0;
  result.rotateDegrees -= glyph.sideways ? 90 : 0;
  return result;
}

template <typename SegmentFn>
void ForEachVerticalSegment(const TextRun& run, std::span<const VisualDecorationGlyph> visual,
                            double central, const SegmentFn& segment) {
  StraightDecorationSegment current{.maximumChunkGap =
                                        kMaximumDecorationGapEm * run.usedFontSizePx};
  const auto withRotation = [&](double left, double baseline, double right) {
    segment(left, baseline, right, current.rotation);
  };
  ForEachDecorationGlyph(run, visual, [&](const TextGlyph& source, std::size_t chunk) {
    current.nextChunk = chunk;
    const TextGlyph glyph = VerticalDecorationGlyph(run.writingMode, source, central);
    if (!visual.empty()) {
      current.advance(glyph, withRotation);
    } else if (DecorationGlyphVisible(glyph)) {
      current.add(glyph, withRotation);
    }
    if (DecorationGlyphVisible(glyph) && glyph.rotateDegrees != 0) {
      current.flush(withRotation);
    }
  });
  current.flush(withRotation);
}

/// Maps a decoration segment laid along x to vertical text. Segments of `sideways-lr` runs are
/// measured a half turn from their final position, like the `sideways-rl` layout.
Transform2d VerticalLocalFromBand(WritingMode mode, double left, double baseline, double rotation) {
  Transform2d localFromHorizontal;
  localFromHorizontal.data[0] = 0;
  localFromHorizontal.data[1] = 1;
  localFromHorizontal.data[2] = -1;
  localFromHorizontal.data[3] = 0;
  const double turn = mode == WritingMode::SidewaysLr ? -1.0 : 1.0;
  return Transform2d::Rotate(rotation * MathConstants<double>::kDegToRad) *
         Transform2d::Translate(left, baseline) * localFromHorizontal *
         Transform2d::Scale(turn, turn);
}

void EmitVerticalSegment(const DecorationBand& band, WritingMode mode, double left, double baseline,
                         double right, double rotation, const Transform2d& deviceFromLocal,
                         const std::function<void(const Path&)>& emit) {
  const Transform2d localFromBand = VerticalLocalFromBand(mode, left, baseline, rotation);
  const auto [top, width] = ResolveDecorationBand(band, localFromBand * deviceFromLocal);
  const double length = right - left;
  const std::size_t points = StyledDecorationPoints(band.style, length, width);
  if (points == 0) {
    return;
  }
  PathBuilder builder(points);
  if (!AppendStyledDecoration(builder, band.style, band.line, 0, top, length, width,
                              ResolveDoubleOutwardSign(band))) {
    return;
  }
  const Path path = builder.build().transformed(localFromBand);
  if (std::all_of(path.points().begin(), path.points().end(), [](const Vector2d& point) {
        return ValidDecorationCoordinate(point.x) && ValidDecorationCoordinate(point.y);
      })) {
    emit(path);
  }
}

/// Emits the line \p band of \p run.
/// @return Whether \p remainingWork refused a part.
bool EmitVerticalDecoration(const TextRun& run, const DecorationBand& band, double central,
                            const Transform2d& deviceFromLocal, std::size_t& remainingWork,
                            const std::function<void(const Path&)>& emit) {
  const auto visual = VisualDecorationGlyphs(run, remainingWork);
  if (!visual) {
    return true;
  }
  detail::DecorationWorkBudget<std::size_t> budget(remainingWork);
  ForEachVerticalSegment(
      run, *visual, central, [&](double left, double baseline, double right, double rotation) {
        const Transform2d localFromBand =
            VerticalLocalFromBand(run.writingMode, left, baseline, rotation);
        const auto [top, width] = ResolveDecorationBand(band, localFromBand * deviceFromLocal);
        (void)top;
        budget.add(StyledDecorationPoints(band.style, right - left, width));
      });
  remainingWork = budget.remaining();
  if (budget.exceeded() || budget.points() == 0) {
    return budget.exceeded();
  }
  ForEachVerticalSegment(run, *visual, central,
                         [&](double left, double baseline, double right, double rotation) {
                           EmitVerticalSegment(band, run.writingMode, left, baseline, right,
                                               rotation, deviceFromLocal, emit);
                         });
  return false;
}

/// Calls `segment(left, baseline, right)` for each straight decoration segment of a run: one for
/// each group of successive glyphs on a baseline. So each wrapped line has its own, and so have
/// text chunks with a wide gap between them and the two sides of a gap that `dx` opens.
///
/// \p visual holds the glyphs in visual order if the run has bidirectional text, or else nothing.
/// Then a segment also ends where another span's glyphs come between, which the global visual order
/// shows. Marks without an advance count in that order but do not change the segment.
template <typename SegmentFn>
void ForEachStraightSegment(const TextRun& run, std::span<const VisualDecorationGlyph> visual,
                            const SegmentFn& segment) {
  StraightDecorationSegment current{.maximumChunkGap =
                                        kMaximumDecorationGapEm * run.usedFontSizePx};
  ForEachDecorationGlyph(run, visual, [&](const TextGlyph& glyph, std::size_t chunk) {
    current.nextChunk = chunk;
    if (!visual.empty()) {
      current.follow(glyph, segment);
    }
    current.openGap(glyph, segment);
    if (DecorationGlyphVisible(glyph)) {
      const auto index = static_cast<std::size_t>(&glyph - run.glyphs.data());
      const double end =
          visual.empty() ? DecorationEnd(run, index) : glyph.xPosition + glyph.xAdvance;
      current.add(glyph, end, segment);
    }
  });
  current.flush(segment);
}

/// Transform to the text from the frame that is turned by \p rotateDegrees around its origin.
Transform2d LocalFromTurnedFrame(double rotateDegrees) {
  return Transform2d::Rotate(rotateDegrees * MathConstants<double>::kDegToRad);
}

/// Finds the glyphs of a run on a path that have a part of a line. These are the visible glyphs,
/// and the characters between them that the font has no glyph for.
class PathDecorationCoverage {
public:
  explicit PathDecorationCoverage(const TextRun& run)
      : visible_(std::count_if(run.glyphs.begin(), run.glyphs.end(), DecorationGlyphVisible)),
        visibleLeft_(visible_) {}

  /// Whether \p glyph has a part of the line. Call this once for each glyph of the run, in order.
  bool covers(const TextGlyph& glyph) {
    if (DecorationGlyphVisible(glyph)) {
      --visibleLeft_;
      return true;
    }
    // INVARIANT: A character that does not fit on its path has no glyph and no rotation either, and
    // its position has no meaning. Only a rotation of zero tells a missing glyph apart.
    return visibleLeft_ > 0 && visibleLeft_ < visible_ && glyph.glyphIndex == 0 &&
           glyph.xAdvance > 0 && glyph.textPathLocalRotateDegrees == 0.0;
  }

private:
  std::ptrdiff_t visible_;
  std::ptrdiff_t visibleLeft_;
};

/// Calls `segment(left, baseline, right, rotation)` for each decoration segment of a horizontal run
/// on a path, in the frame that is turned by `rotation` degrees. Glyphs on a straight part of the
/// path share a segment, as they do on a line without a path, up to a gap that `dx` opens. On a
/// curve each glyph has its own, which goes on over the spacing up to the next glyph. A glyph that
/// `rotate` turns has its own too, up to \ref DecorationEnd. A character without a glyph has a part
/// of the line if it is between two glyphs.
///
/// \p visual holds the glyphs in visual order if the run has bidirectional text, or else nothing.
template <typename SegmentFn>
void ForEachPathSegment(const TextRun& run, std::span<const VisualDecorationGlyph> visual,
                        const SegmentFn& segment) {
  StraightDecorationSegment current{.maximumChunkGap =
                                        kMaximumDecorationGapEm * run.usedFontSizePx};
  const auto withRotation = [&](double left, double baseline, double right) {
    segment(left, baseline, right, current.rotation);
  };
  PathDecorationCoverage coverage(run);
  double spacingBeforeGlyph = 0;
  ForEachDecorationGlyph(run, visual, [&](const TextGlyph& source, std::size_t chunk) {
    current.nextChunk = chunk;
    spacingBeforeGlyph += source.xKern;
    const Vector2d position = LocalFromTurnedFrame(source.rotateDegrees)
                                  .inverse()
                                  .transformPosition({source.xPosition, source.yPosition});
    TextGlyph glyph = source;
    glyph.xPosition = position.x;
    glyph.yPosition = position.y;
    const bool covered = coverage.covers(source);
    if (covered) {
      if (chunk == current.chunk && (visual.empty() || current.consecutive(glyph))) {
        current.right += spacingBeforeGlyph;
        current.trimOverlap(glyph);
      }
      spacingBeforeGlyph = 0;
    }
    const bool turned = covered && source.textPathLocalRotateDegrees.value_or(0) != 0;
    if (turned) {
      current.flush(withRotation);
      const auto index = static_cast<std::size_t>(&source - run.glyphs.data());
      glyph.xAdvance = DecorationEnd(run, index) - source.xPosition;
    }
    if (!visual.empty()) {
      current.follow(glyph, withRotation);
    }
    current.openGap(glyph, withRotation);
    if (covered) {
      current.add(glyph, withRotation);
    }
    if (turned) {
      current.flush(withRotation);
    }
    spacingBeforeGlyph += source.trailingSpacing;
  });
  current.flush(withRotation);
}

/// Emits the line \p band of \p run, a horizontal run on a path.
/// @return Whether \p remainingWork refused a part.
bool EmitPathDecoration(const TextRun& run, const DecorationBand& band,
                        const Transform2d& deviceFromLocal, std::size_t& remainingWork,
                        const std::function<void(const Path&)>& emit) {
  const auto visual = VisualDecorationGlyphs(run, remainingWork);
  if (!visual) {
    return true;
  }
  bool refused = false;
  ForEachPathSegment(
      run, *visual, [&](double left, double baseline, double right, double rotation) {
        const Transform2d localFromSegment = LocalFromTurnedFrame(rotation);
        const auto [top, width] = ResolveDecorationBand(band, localFromSegment * deviceFromLocal);
        const std::size_t points = StyledDecorationPoints(band.style, right - left, width);
        if (points == 0 || refused) {
          return;
        }
        if (!ChargeDecorationWork(points, remainingWork)) {
          refused = true;
          return;
        }
        PathBuilder builder(points);
        if (AppendStyledDecoration(builder, band.style, band.line, left, baseline + top, right,
                                   width, ResolveDoubleOutwardSign(band))) {
          emit(builder.build().transformed(localFromSegment));
        }
      });
  return refused;
}

/// Emits the line \p band of \p run.
/// @return Whether \p remainingWork refused a part.
bool EmitStraightDecoration(const TextRun& run, const DecorationBand& band, double top,
                            double width, std::size_t& remainingWork,
                            const std::function<void(const Path&)>& emit) {
  const auto visual = VisualDecorationGlyphs(run, remainingWork);
  if (!visual) {
    return true;
  }
  // INVARIANT: Size the bounded builder for every segment before appending any of them.
  detail::DecorationWorkBudget<std::size_t> budget(remainingWork);
  ForEachStraightSegment(run, *visual, [&](double left, double, double right) {
    budget.add(StyledDecorationPoints(band.style, right - left, width));
  });
  remainingWork = budget.remaining();
  if (budget.exceeded() || budget.points() == 0) {
    return budget.exceeded();
  }
  PathBuilder builder(budget.points());
  ForEachStraightSegment(run, *visual, [&](double left, double baseline, double right) {
    (void)AppendStyledDecoration(builder, band.style, band.line, left, baseline + top, right, width,
                                 ResolveDoubleOutwardSign(band));
  });
  if (!builder.empty()) {
    emit(builder.build());
  }
  return false;
}

/// Emits the line \p band of \p run, a horizontal run. \p rotated says whether it has a turned
/// glyph.
/// @return Whether \p remainingWork refused a part.
bool EmitHorizontalDecoration(const TextRun& run, const DecorationBand& band, bool rotated,
                              const Transform2d& deviceFromLocal, std::size_t& remainingWork,
                              const std::function<void(const Path&)>& emit) {
  if (!rotated) {
    const auto [top, width] = ResolveDecorationBand(band, deviceFromLocal);
    return EmitStraightDecoration(run, band, top, width, remainingWork, emit);
  }
  return run.onPath ? EmitPathDecoration(run, band, deviceFromLocal, remainingWork, emit)
                    : EmitRotatedDecoration(run, band, deviceFromLocal, remainingWork, emit);
}

}  // namespace

bool EmitTextDecorationPaths(const TextRun& run, const components::TextDecorationOrigin& origin,
                             TextDecoration emittedLines, std::size_t originCount, float fontSize,
                             const TextEngine& engine, const Transform2d& deviceFromLocal,
                             std::size_t& remainingWork,
                             const std::function<void(const Path&)>& emit) {
  const TextDecoration lines = origin.lines & emittedLines;
  const std::size_t lineCount =
      static_cast<std::size_t>(hasFlag(lines, TextDecoration::Underline)) +
      static_cast<std::size_t>(hasFlag(lines, TextDecoration::Overline)) +
      static_cast<std::size_t>(hasFlag(lines, TextDecoration::LineThrough));
  if (lineCount == 0) {
    return false;
  }
  // INVARIANT: Each glyph costs 4 work units for each emitted line, so the passes beneath and above
  // the text together charge an origin once for each of its lines.
  if (run.glyphs.size() > remainingWork / (4 * lineCount)) {
    remainingWork = 0;
    return true;
  }
  remainingWork -= run.glyphs.size() * 4 * lineCount;
  const DecorationMetrics metrics = GetDecorationMetrics(run, origin, fontSize, engine);
  const bool rotated = std::any_of(run.glyphs.begin(), run.glyphs.end(),
                                   [](const auto& glyph) { return glyph.rotateDegrees != 0; });
  bool refused = false;
  for (const auto line :
       {TextDecoration::Underline, TextDecoration::Overline, TextDecoration::LineThrough}) {
    if (!hasFlag(origin.lines, line) || !hasFlag(emittedLines, line)) {
      continue;
    }
    const double automatic = line == TextDecoration::LineThrough && metrics.strikeWidth > 0
                                 ? metrics.strikeWidth
                                 : metrics.automaticWidth;
    const DecorationBand band{line,
                              origin.style,
                              origin.lines,
                              origin.thickness,
                              originCount,
                              automatic,
                              metrics.underlineWidth,
                              DecorationOffset(line, metrics),
                              run.writingMode,
                              metrics.ascent,
                              metrics.descent,
                              origin.underlineOffset,
                              origin.underlinePosition};
    if (isVertical(run.writingMode)) {
      if (run.onPath) {
        refused |= EmitVerticalPathDecoration(run, band, metrics.central, deviceFromLocal,
                                              remainingWork, emit);
      } else {
        refused |= EmitVerticalDecoration(run, band, metrics.central, deviceFromLocal,
                                          remainingWork, emit);
      }
    } else {
      refused |= EmitHorizontalDecoration(run, band, rotated, deviceFromLocal, remainingWork, emit);
    }
  }
  return refused;
}

namespace {

constexpr double kCircleKappa = 0.5522847498307936;

struct EmphasisCodeRange {
  char32_t first;
  char32_t last;
};

bool CodepointInRanges(char32_t cp, std::span<const EmphasisCodeRange> ranges) {
  const auto it =
      std::lower_bound(ranges.begin(), ranges.end(), cp,
                       [](const EmphasisCodeRange& r, char32_t value) { return r.last < value; });
  return it != ranges.end() && cp >= it->first;
}

bool ShouldSkipEmphasisCodepoint(char32_t cp) {
  // SPEC: CSS Text Decoration 3 section 3.1 skips Unicode Z*, C*, and P* categories except
  // punctuation whose NFKC normalization is one of # % & * @ section pilcrow dagger ddagger
  // permille permyriad asterism (Unicode 16.0.0).
  static constexpr std::array<EmphasisCodeRange, 835> kSkippedRanges{{
      {0x0000, 0x0022},   {0x0027, 0x0029},   {0x002C, 0x002F},    {0x003A, 0x003B},
      {0x003F, 0x003F},   {0x005B, 0x005D},   {0x005F, 0x005F},    {0x007B, 0x007B},
      {0x007D, 0x007D},   {0x007F, 0x00A1},   {0x00AB, 0x00AB},    {0x00AD, 0x00AD},
      {0x00B7, 0x00B7},   {0x00BB, 0x00BB},   {0x00BF, 0x00BF},    {0x0378, 0x0379},
      {0x037E, 0x037E},   {0x0380, 0x0383},   {0x0387, 0x0387},    {0x038B, 0x038B},
      {0x038D, 0x038D},   {0x03A2, 0x03A2},   {0x0530, 0x0530},    {0x0557, 0x0558},
      {0x055A, 0x055F},   {0x0589, 0x058C},   {0x0590, 0x0590},    {0x05BE, 0x05BE},
      {0x05C0, 0x05C0},   {0x05C3, 0x05C3},   {0x05C6, 0x05C6},    {0x05C8, 0x05CF},
      {0x05EB, 0x05EE},   {0x05F3, 0x0605},   {0x0609, 0x060A},    {0x060C, 0x060D},
      {0x061B, 0x061F},   {0x066A, 0x066D},   {0x06D4, 0x06D4},    {0x06DD, 0x06DD},
      {0x0700, 0x070F},   {0x074B, 0x074C},   {0x07B2, 0x07BF},    {0x07F7, 0x07F9},
      {0x07FB, 0x07FC},   {0x082E, 0x083F},   {0x085C, 0x085F},    {0x086B, 0x086F},
      {0x088F, 0x0896},   {0x08E2, 0x08E2},   {0x0964, 0x0965},    {0x0970, 0x0970},
      {0x0984, 0x0984},   {0x098D, 0x098E},   {0x0991, 0x0992},    {0x09A9, 0x09A9},
      {0x09B1, 0x09B1},   {0x09B3, 0x09B5},   {0x09BA, 0x09BB},    {0x09C5, 0x09C6},
      {0x09C9, 0x09CA},   {0x09CF, 0x09D6},   {0x09D8, 0x09DB},    {0x09DE, 0x09DE},
      {0x09E4, 0x09E5},   {0x09FD, 0x09FD},   {0x09FF, 0x0A00},    {0x0A04, 0x0A04},
      {0x0A0B, 0x0A0E},   {0x0A11, 0x0A12},   {0x0A29, 0x0A29},    {0x0A31, 0x0A31},
      {0x0A34, 0x0A34},   {0x0A37, 0x0A37},   {0x0A3A, 0x0A3B},    {0x0A3D, 0x0A3D},
      {0x0A43, 0x0A46},   {0x0A49, 0x0A4A},   {0x0A4E, 0x0A50},    {0x0A52, 0x0A58},
      {0x0A5D, 0x0A5D},   {0x0A5F, 0x0A65},   {0x0A76, 0x0A80},    {0x0A84, 0x0A84},
      {0x0A8E, 0x0A8E},   {0x0A92, 0x0A92},   {0x0AA9, 0x0AA9},    {0x0AB1, 0x0AB1},
      {0x0AB4, 0x0AB4},   {0x0ABA, 0x0ABB},   {0x0AC6, 0x0AC6},    {0x0ACA, 0x0ACA},
      {0x0ACE, 0x0ACF},   {0x0AD1, 0x0ADF},   {0x0AE4, 0x0AE5},    {0x0AF0, 0x0AF0},
      {0x0AF2, 0x0AF8},   {0x0B00, 0x0B00},   {0x0B04, 0x0B04},    {0x0B0D, 0x0B0E},
      {0x0B11, 0x0B12},   {0x0B29, 0x0B29},   {0x0B31, 0x0B31},    {0x0B34, 0x0B34},
      {0x0B3A, 0x0B3B},   {0x0B45, 0x0B46},   {0x0B49, 0x0B4A},    {0x0B4E, 0x0B54},
      {0x0B58, 0x0B5B},   {0x0B5E, 0x0B5E},   {0x0B64, 0x0B65},    {0x0B78, 0x0B81},
      {0x0B84, 0x0B84},   {0x0B8B, 0x0B8D},   {0x0B91, 0x0B91},    {0x0B96, 0x0B98},
      {0x0B9B, 0x0B9B},   {0x0B9D, 0x0B9D},   {0x0BA0, 0x0BA2},    {0x0BA5, 0x0BA7},
      {0x0BAB, 0x0BAD},   {0x0BBA, 0x0BBD},   {0x0BC3, 0x0BC5},    {0x0BC9, 0x0BC9},
      {0x0BCE, 0x0BCF},   {0x0BD1, 0x0BD6},   {0x0BD8, 0x0BE5},    {0x0BFB, 0x0BFF},
      {0x0C0D, 0x0C0D},   {0x0C11, 0x0C11},   {0x0C29, 0x0C29},    {0x0C3A, 0x0C3B},
      {0x0C45, 0x0C45},   {0x0C49, 0x0C49},   {0x0C4E, 0x0C54},    {0x0C57, 0x0C57},
      {0x0C5B, 0x0C5C},   {0x0C5E, 0x0C5F},   {0x0C64, 0x0C65},    {0x0C70, 0x0C77},
      {0x0C84, 0x0C84},   {0x0C8D, 0x0C8D},   {0x0C91, 0x0C91},    {0x0CA9, 0x0CA9},
      {0x0CB4, 0x0CB4},   {0x0CBA, 0x0CBB},   {0x0CC5, 0x0CC5},    {0x0CC9, 0x0CC9},
      {0x0CCE, 0x0CD4},   {0x0CD7, 0x0CDC},   {0x0CDF, 0x0CDF},    {0x0CE4, 0x0CE5},
      {0x0CF0, 0x0CF0},   {0x0CF4, 0x0CFF},   {0x0D0D, 0x0D0D},    {0x0D11, 0x0D11},
      {0x0D45, 0x0D45},   {0x0D49, 0x0D49},   {0x0D50, 0x0D53},    {0x0D64, 0x0D65},
      {0x0D80, 0x0D80},   {0x0D84, 0x0D84},   {0x0D97, 0x0D99},    {0x0DB2, 0x0DB2},
      {0x0DBC, 0x0DBC},   {0x0DBE, 0x0DBF},   {0x0DC7, 0x0DC9},    {0x0DCB, 0x0DCE},
      {0x0DD5, 0x0DD5},   {0x0DD7, 0x0DD7},   {0x0DE0, 0x0DE5},    {0x0DF0, 0x0DF1},
      {0x0DF4, 0x0E00},   {0x0E3B, 0x0E3E},   {0x0E4F, 0x0E4F},    {0x0E5A, 0x0E80},
      {0x0E83, 0x0E83},   {0x0E85, 0x0E85},   {0x0E8B, 0x0E8B},    {0x0EA4, 0x0EA4},
      {0x0EA6, 0x0EA6},   {0x0EBE, 0x0EBF},   {0x0EC5, 0x0EC5},    {0x0EC7, 0x0EC7},
      {0x0ECF, 0x0ECF},   {0x0EDA, 0x0EDB},   {0x0EE0, 0x0EFF},    {0x0F04, 0x0F12},
      {0x0F14, 0x0F14},   {0x0F3A, 0x0F3D},   {0x0F48, 0x0F48},    {0x0F6D, 0x0F70},
      {0x0F85, 0x0F85},   {0x0F98, 0x0F98},   {0x0FBD, 0x0FBD},    {0x0FCD, 0x0FCD},
      {0x0FD0, 0x0FD4},   {0x0FD9, 0x0FFF},   {0x104A, 0x104F},    {0x10C6, 0x10C6},
      {0x10C8, 0x10CC},   {0x10CE, 0x10CF},   {0x10FB, 0x10FB},    {0x1249, 0x1249},
      {0x124E, 0x124F},   {0x1257, 0x1257},   {0x1259, 0x1259},    {0x125E, 0x125F},
      {0x1289, 0x1289},   {0x128E, 0x128F},   {0x12B1, 0x12B1},    {0x12B6, 0x12B7},
      {0x12BF, 0x12BF},   {0x12C1, 0x12C1},   {0x12C6, 0x12C7},    {0x12D7, 0x12D7},
      {0x1311, 0x1311},   {0x1316, 0x1317},   {0x135B, 0x135C},    {0x1360, 0x1368},
      {0x137D, 0x137F},   {0x139A, 0x139F},   {0x13F6, 0x13F7},    {0x13FE, 0x1400},
      {0x166E, 0x166E},   {0x1680, 0x1680},   {0x169B, 0x169F},    {0x16EB, 0x16ED},
      {0x16F9, 0x16FF},   {0x1716, 0x171E},   {0x1735, 0x173F},    {0x1754, 0x175F},
      {0x176D, 0x176D},   {0x1771, 0x1771},   {0x1774, 0x177F},    {0x17D4, 0x17D6},
      {0x17D8, 0x17DA},   {0x17DE, 0x17DF},   {0x17EA, 0x17EF},    {0x17FA, 0x180A},
      {0x180E, 0x180E},   {0x181A, 0x181F},   {0x1879, 0x187F},    {0x18AB, 0x18AF},
      {0x18F6, 0x18FF},   {0x191F, 0x191F},   {0x192C, 0x192F},    {0x193C, 0x193F},
      {0x1941, 0x1945},   {0x196E, 0x196F},   {0x1975, 0x197F},    {0x19AC, 0x19AF},
      {0x19CA, 0x19CF},   {0x19DB, 0x19DD},   {0x1A1C, 0x1A1F},    {0x1A5F, 0x1A5F},
      {0x1A7D, 0x1A7E},   {0x1A8A, 0x1A8F},   {0x1A9A, 0x1AA6},    {0x1AA8, 0x1AAF},
      {0x1ACF, 0x1AFF},   {0x1B4D, 0x1B4F},   {0x1B5A, 0x1B60},    {0x1B7D, 0x1B7F},
      {0x1BF4, 0x1BFF},   {0x1C38, 0x1C3F},   {0x1C4A, 0x1C4C},    {0x1C7E, 0x1C7F},
      {0x1C8B, 0x1C8F},   {0x1CBB, 0x1CBC},   {0x1CC0, 0x1CCF},    {0x1CD3, 0x1CD3},
      {0x1CFB, 0x1CFF},   {0x1F16, 0x1F17},   {0x1F1E, 0x1F1F},    {0x1F46, 0x1F47},
      {0x1F4E, 0x1F4F},   {0x1F58, 0x1F58},   {0x1F5A, 0x1F5A},    {0x1F5C, 0x1F5C},
      {0x1F5E, 0x1F5E},   {0x1F7E, 0x1F7F},   {0x1FB5, 0x1FB5},    {0x1FC5, 0x1FC5},
      {0x1FD4, 0x1FD5},   {0x1FDC, 0x1FDC},   {0x1FF0, 0x1FF1},    {0x1FF5, 0x1FF5},
      {0x1FFF, 0x201F},   {0x2022, 0x202F},   {0x2032, 0x2041},    {0x2043, 0x2043},
      {0x2045, 0x2051},   {0x2053, 0x206F},   {0x2072, 0x2073},    {0x207D, 0x207E},
      {0x208D, 0x208F},   {0x209D, 0x209F},   {0x20C1, 0x20CF},    {0x20F1, 0x20FF},
      {0x218C, 0x218F},   {0x2308, 0x230B},   {0x2329, 0x232A},    {0x242A, 0x243F},
      {0x244B, 0x245F},   {0x2768, 0x2775},   {0x27C5, 0x27C6},    {0x27E6, 0x27EF},
      {0x2983, 0x2998},   {0x29D8, 0x29DB},   {0x29FC, 0x29FD},    {0x2B74, 0x2B75},
      {0x2B96, 0x2B96},   {0x2CF4, 0x2CFC},   {0x2CFE, 0x2CFF},    {0x2D26, 0x2D26},
      {0x2D28, 0x2D2C},   {0x2D2E, 0x2D2F},   {0x2D68, 0x2D6E},    {0x2D70, 0x2D7E},
      {0x2D97, 0x2D9F},   {0x2DA7, 0x2DA7},   {0x2DAF, 0x2DAF},    {0x2DB7, 0x2DB7},
      {0x2DBF, 0x2DBF},   {0x2DC7, 0x2DC7},   {0x2DCF, 0x2DCF},    {0x2DD7, 0x2DD7},
      {0x2DDF, 0x2DDF},   {0x2E00, 0x2E2E},   {0x2E30, 0x2E4F},    {0x2E52, 0x2E7F},
      {0x2E9A, 0x2E9A},   {0x2EF4, 0x2EFF},   {0x2FD6, 0x2FEF},    {0x3000, 0x3003},
      {0x3008, 0x3011},   {0x3014, 0x301F},   {0x3030, 0x3030},    {0x303D, 0x303D},
      {0x3040, 0x3040},   {0x3097, 0x3098},   {0x30A0, 0x30A0},    {0x30FB, 0x30FB},
      {0x3100, 0x3104},   {0x3130, 0x3130},   {0x318F, 0x318F},    {0x31E6, 0x31EE},
      {0x321F, 0x321F},   {0xA48D, 0xA48F},   {0xA4C7, 0xA4CF},    {0xA4FE, 0xA4FF},
      {0xA60D, 0xA60F},   {0xA62C, 0xA63F},   {0xA673, 0xA673},    {0xA67E, 0xA67E},
      {0xA6F2, 0xA6FF},   {0xA7CE, 0xA7CF},   {0xA7D2, 0xA7D2},    {0xA7D4, 0xA7D4},
      {0xA7DD, 0xA7F1},   {0xA82D, 0xA82F},   {0xA83A, 0xA83F},    {0xA874, 0xA87F},
      {0xA8C6, 0xA8CF},   {0xA8DA, 0xA8DF},   {0xA8F8, 0xA8FA},    {0xA8FC, 0xA8FC},
      {0xA92E, 0xA92F},   {0xA954, 0xA95F},   {0xA97D, 0xA97F},    {0xA9C1, 0xA9CE},
      {0xA9DA, 0xA9DF},   {0xA9FF, 0xA9FF},   {0xAA37, 0xAA3F},    {0xAA4E, 0xAA4F},
      {0xAA5A, 0xAA5F},   {0xAAC3, 0xAADA},   {0xAADE, 0xAADF},    {0xAAF0, 0xAAF1},
      {0xAAF7, 0xAB00},   {0xAB07, 0xAB08},   {0xAB0F, 0xAB10},    {0xAB17, 0xAB1F},
      {0xAB27, 0xAB27},   {0xAB2F, 0xAB2F},   {0xAB6C, 0xAB6F},    {0xABEB, 0xABEB},
      {0xABEE, 0xABEF},   {0xABFA, 0xABFF},   {0xD7A4, 0xD7AF},    {0xD7C7, 0xD7CA},
      {0xD7FC, 0xF8FF},   {0xFA6E, 0xFA6F},   {0xFADA, 0xFAFF},    {0xFB07, 0xFB12},
      {0xFB18, 0xFB1C},   {0xFB37, 0xFB37},   {0xFB3D, 0xFB3D},    {0xFB3F, 0xFB3F},
      {0xFB42, 0xFB42},   {0xFB45, 0xFB45},   {0xFBC3, 0xFBD2},    {0xFD3E, 0xFD3F},
      {0xFD90, 0xFD91},   {0xFDC8, 0xFDCE},   {0xFDD0, 0xFDEF},    {0xFE10, 0xFE1F},
      {0xFE30, 0xFE5E},   {0xFE63, 0xFE63},   {0xFE67, 0xFE68},    {0xFE6C, 0xFE6F},
      {0xFE75, 0xFE75},   {0xFEFD, 0xFF02},   {0xFF07, 0xFF09},    {0xFF0C, 0xFF0F},
      {0xFF1A, 0xFF1B},   {0xFF1F, 0xFF1F},   {0xFF3B, 0xFF3D},    {0xFF3F, 0xFF3F},
      {0xFF5B, 0xFF5B},   {0xFF5D, 0xFF5D},   {0xFF5F, 0xFF65},    {0xFFBF, 0xFFC1},
      {0xFFC8, 0xFFC9},   {0xFFD0, 0xFFD1},   {0xFFD8, 0xFFD9},    {0xFFDD, 0xFFDF},
      {0xFFE7, 0xFFE7},   {0xFFEF, 0xFFFB},   {0xFFFE, 0xFFFF},    {0x1000C, 0x1000C},
      {0x10027, 0x10027}, {0x1003B, 0x1003B}, {0x1003E, 0x1003E},  {0x1004E, 0x1004F},
      {0x1005E, 0x1007F}, {0x100FB, 0x10106}, {0x10134, 0x10136},  {0x1018F, 0x1018F},
      {0x1019D, 0x1019F}, {0x101A1, 0x101CF}, {0x101FE, 0x1027F},  {0x1029D, 0x1029F},
      {0x102D1, 0x102DF}, {0x102FC, 0x102FF}, {0x10324, 0x1032C},  {0x1034B, 0x1034F},
      {0x1037B, 0x1037F}, {0x1039E, 0x1039F}, {0x103C4, 0x103C7},  {0x103D0, 0x103D0},
      {0x103D6, 0x103FF}, {0x1049E, 0x1049F}, {0x104AA, 0x104AF},  {0x104D4, 0x104D7},
      {0x104FC, 0x104FF}, {0x10528, 0x1052F}, {0x10564, 0x1056F},  {0x1057B, 0x1057B},
      {0x1058B, 0x1058B}, {0x10593, 0x10593}, {0x10596, 0x10596},  {0x105A2, 0x105A2},
      {0x105B2, 0x105B2}, {0x105BA, 0x105BA}, {0x105BD, 0x105BF},  {0x105F4, 0x105FF},
      {0x10737, 0x1073F}, {0x10756, 0x1075F}, {0x10768, 0x1077F},  {0x10786, 0x10786},
      {0x107B1, 0x107B1}, {0x107BB, 0x107FF}, {0x10806, 0x10807},  {0x10809, 0x10809},
      {0x10836, 0x10836}, {0x10839, 0x1083B}, {0x1083D, 0x1083E},  {0x10856, 0x10857},
      {0x1089F, 0x108A6}, {0x108B0, 0x108DF}, {0x108F3, 0x108F3},  {0x108F6, 0x108FA},
      {0x1091C, 0x1091F}, {0x1093A, 0x1097F}, {0x109B8, 0x109BB},  {0x109D0, 0x109D1},
      {0x10A04, 0x10A04}, {0x10A07, 0x10A0B}, {0x10A14, 0x10A14},  {0x10A18, 0x10A18},
      {0x10A36, 0x10A37}, {0x10A3B, 0x10A3E}, {0x10A49, 0x10A5F},  {0x10A7F, 0x10A7F},
      {0x10AA0, 0x10ABF}, {0x10AE7, 0x10AEA}, {0x10AF0, 0x10AFF},  {0x10B36, 0x10B3F},
      {0x10B56, 0x10B57}, {0x10B73, 0x10B77}, {0x10B92, 0x10BA8},  {0x10BB0, 0x10BFF},
      {0x10C49, 0x10C7F}, {0x10CB3, 0x10CBF}, {0x10CF3, 0x10CF9},  {0x10D28, 0x10D2F},
      {0x10D3A, 0x10D3F}, {0x10D66, 0x10D68}, {0x10D6E, 0x10D6E},  {0x10D86, 0x10D8D},
      {0x10D90, 0x10E5F}, {0x10E7F, 0x10E7F}, {0x10EAA, 0x10EAA},  {0x10EAD, 0x10EAF},
      {0x10EB2, 0x10EC1}, {0x10EC5, 0x10EFB}, {0x10F28, 0x10F2F},  {0x10F55, 0x10F6F},
      {0x10F86, 0x10FAF}, {0x10FCC, 0x10FDF}, {0x10FF7, 0x10FFF},  {0x11047, 0x11051},
      {0x11076, 0x1107E}, {0x110BB, 0x110C1}, {0x110C3, 0x110CF},  {0x110E9, 0x110EF},
      {0x110FA, 0x110FF}, {0x11135, 0x11135}, {0x11140, 0x11143},  {0x11148, 0x1114F},
      {0x11174, 0x11175}, {0x11177, 0x1117F}, {0x111C5, 0x111C8},  {0x111CD, 0x111CD},
      {0x111DB, 0x111DB}, {0x111DD, 0x111E0}, {0x111F5, 0x111FF},  {0x11212, 0x11212},
      {0x11238, 0x1123D}, {0x11242, 0x1127F}, {0x11287, 0x11287},  {0x11289, 0x11289},
      {0x1128E, 0x1128E}, {0x1129E, 0x1129E}, {0x112A9, 0x112AF},  {0x112EB, 0x112EF},
      {0x112FA, 0x112FF}, {0x11304, 0x11304}, {0x1130D, 0x1130E},  {0x11311, 0x11312},
      {0x11329, 0x11329}, {0x11331, 0x11331}, {0x11334, 0x11334},  {0x1133A, 0x1133A},
      {0x11345, 0x11346}, {0x11349, 0x1134A}, {0x1134E, 0x1134F},  {0x11351, 0x11356},
      {0x11358, 0x1135C}, {0x11364, 0x11365}, {0x1136D, 0x1136F},  {0x11375, 0x1137F},
      {0x1138A, 0x1138A}, {0x1138C, 0x1138D}, {0x1138F, 0x1138F},  {0x113B6, 0x113B6},
      {0x113C1, 0x113C1}, {0x113C3, 0x113C4}, {0x113C6, 0x113C6},  {0x113CB, 0x113CB},
      {0x113D4, 0x113E0}, {0x113E3, 0x113FF}, {0x1144B, 0x1144F},  {0x1145A, 0x1145D},
      {0x11462, 0x1147F}, {0x114C6, 0x114C6}, {0x114C8, 0x114CF},  {0x114DA, 0x1157F},
      {0x115B6, 0x115B7}, {0x115C1, 0x115D7}, {0x115DE, 0x115FF},  {0x11641, 0x11643},
      {0x11645, 0x1164F}, {0x1165A, 0x1167F}, {0x116B9, 0x116BF},  {0x116CA, 0x116CF},
      {0x116E4, 0x116FF}, {0x1171B, 0x1171C}, {0x1172C, 0x1172F},  {0x1173C, 0x1173E},
      {0x11747, 0x117FF}, {0x1183B, 0x1189F}, {0x118F3, 0x118FE},  {0x11907, 0x11908},
      {0x1190A, 0x1190B}, {0x11914, 0x11914}, {0x11917, 0x11917},  {0x11936, 0x11936},
      {0x11939, 0x1193A}, {0x11944, 0x1194F}, {0x1195A, 0x1199F},  {0x119A8, 0x119A9},
      {0x119D8, 0x119D9}, {0x119E2, 0x119E2}, {0x119E5, 0x119FF},  {0x11A3F, 0x11A46},
      {0x11A48, 0x11A4F}, {0x11A9A, 0x11A9C}, {0x11A9E, 0x11AAF},  {0x11AF9, 0x11BBF},
      {0x11BE1, 0x11BEF}, {0x11BFA, 0x11BFF}, {0x11C09, 0x11C09},  {0x11C37, 0x11C37},
      {0x11C41, 0x11C4F}, {0x11C6D, 0x11C71}, {0x11C90, 0x11C91},  {0x11CA8, 0x11CA8},
      {0x11CB7, 0x11CFF}, {0x11D07, 0x11D07}, {0x11D0A, 0x11D0A},  {0x11D37, 0x11D39},
      {0x11D3B, 0x11D3B}, {0x11D3E, 0x11D3E}, {0x11D48, 0x11D4F},  {0x11D5A, 0x11D5F},
      {0x11D66, 0x11D66}, {0x11D69, 0x11D69}, {0x11D8F, 0x11D8F},  {0x11D92, 0x11D92},
      {0x11D99, 0x11D9F}, {0x11DAA, 0x11EDF}, {0x11EF7, 0x11EFF},  {0x11F11, 0x11F11},
      {0x11F3B, 0x11F3D}, {0x11F43, 0x11F4F}, {0x11F5B, 0x11FAF},  {0x11FB1, 0x11FBF},
      {0x11FF2, 0x11FFF}, {0x1239A, 0x123FF}, {0x1246F, 0x1247F},  {0x12544, 0x12F8F},
      {0x12FF1, 0x12FFF}, {0x13430, 0x1343F}, {0x13456, 0x1345F},  {0x143FB, 0x143FF},
      {0x14647, 0x160FF}, {0x1613A, 0x167FF}, {0x16A39, 0x16A3F},  {0x16A5F, 0x16A5F},
      {0x16A6A, 0x16A6F}, {0x16ABF, 0x16ABF}, {0x16ACA, 0x16ACF},  {0x16AEE, 0x16AEF},
      {0x16AF5, 0x16AFF}, {0x16B37, 0x16B3B}, {0x16B44, 0x16B44},  {0x16B46, 0x16B4F},
      {0x16B5A, 0x16B5A}, {0x16B62, 0x16B62}, {0x16B78, 0x16B7C},  {0x16B90, 0x16D3F},
      {0x16D6D, 0x16D6F}, {0x16D7A, 0x16E3F}, {0x16E97, 0x16EFF},  {0x16F4B, 0x16F4E},
      {0x16F88, 0x16F8E}, {0x16FA0, 0x16FDF}, {0x16FE2, 0x16FE2},  {0x16FE5, 0x16FEF},
      {0x16FF2, 0x16FFF}, {0x187F8, 0x187FF}, {0x18CD6, 0x18CFE},  {0x18D09, 0x1AFEF},
      {0x1AFF4, 0x1AFF4}, {0x1AFFC, 0x1AFFC}, {0x1AFFF, 0x1AFFF},  {0x1B123, 0x1B131},
      {0x1B133, 0x1B14F}, {0x1B153, 0x1B154}, {0x1B156, 0x1B163},  {0x1B168, 0x1B16F},
      {0x1B2FC, 0x1BBFF}, {0x1BC6B, 0x1BC6F}, {0x1BC7D, 0x1BC7F},  {0x1BC89, 0x1BC8F},
      {0x1BC9A, 0x1BC9B}, {0x1BC9F, 0x1CBFF}, {0x1CCFA, 0x1CCFF},  {0x1CEB4, 0x1CEFF},
      {0x1CF2E, 0x1CF2F}, {0x1CF47, 0x1CF4F}, {0x1CFC4, 0x1CFFF},  {0x1D0F6, 0x1D0FF},
      {0x1D127, 0x1D128}, {0x1D173, 0x1D17A}, {0x1D1EB, 0x1D1FF},  {0x1D246, 0x1D2BF},
      {0x1D2D4, 0x1D2DF}, {0x1D2F4, 0x1D2FF}, {0x1D357, 0x1D35F},  {0x1D379, 0x1D3FF},
      {0x1D455, 0x1D455}, {0x1D49D, 0x1D49D}, {0x1D4A0, 0x1D4A1},  {0x1D4A3, 0x1D4A4},
      {0x1D4A7, 0x1D4A8}, {0x1D4AD, 0x1D4AD}, {0x1D4BA, 0x1D4BA},  {0x1D4BC, 0x1D4BC},
      {0x1D4C4, 0x1D4C4}, {0x1D506, 0x1D506}, {0x1D50B, 0x1D50C},  {0x1D515, 0x1D515},
      {0x1D51D, 0x1D51D}, {0x1D53A, 0x1D53A}, {0x1D53F, 0x1D53F},  {0x1D545, 0x1D545},
      {0x1D547, 0x1D549}, {0x1D551, 0x1D551}, {0x1D6A6, 0x1D6A7},  {0x1D7CC, 0x1D7CD},
      {0x1DA87, 0x1DA9A}, {0x1DAA0, 0x1DAA0}, {0x1DAB0, 0x1DEFF},  {0x1DF1F, 0x1DF24},
      {0x1DF2B, 0x1DFFF}, {0x1E007, 0x1E007}, {0x1E019, 0x1E01A},  {0x1E022, 0x1E022},
      {0x1E025, 0x1E025}, {0x1E02B, 0x1E02F}, {0x1E06E, 0x1E08E},  {0x1E090, 0x1E0FF},
      {0x1E12D, 0x1E12F}, {0x1E13E, 0x1E13F}, {0x1E14A, 0x1E14D},  {0x1E150, 0x1E28F},
      {0x1E2AF, 0x1E2BF}, {0x1E2FA, 0x1E2FE}, {0x1E300, 0x1E4CF},  {0x1E4FA, 0x1E5CF},
      {0x1E5FB, 0x1E7DF}, {0x1E7E7, 0x1E7E7}, {0x1E7EC, 0x1E7EC},  {0x1E7EF, 0x1E7EF},
      {0x1E7FF, 0x1E7FF}, {0x1E8C5, 0x1E8C6}, {0x1E8D7, 0x1E8FF},  {0x1E94C, 0x1E94F},
      {0x1E95A, 0x1EC70}, {0x1ECB5, 0x1ED00}, {0x1ED3E, 0x1EDFF},  {0x1EE04, 0x1EE04},
      {0x1EE20, 0x1EE20}, {0x1EE23, 0x1EE23}, {0x1EE25, 0x1EE26},  {0x1EE28, 0x1EE28},
      {0x1EE33, 0x1EE33}, {0x1EE38, 0x1EE38}, {0x1EE3A, 0x1EE3A},  {0x1EE3C, 0x1EE41},
      {0x1EE43, 0x1EE46}, {0x1EE48, 0x1EE48}, {0x1EE4A, 0x1EE4A},  {0x1EE4C, 0x1EE4C},
      {0x1EE50, 0x1EE50}, {0x1EE53, 0x1EE53}, {0x1EE55, 0x1EE56},  {0x1EE58, 0x1EE58},
      {0x1EE5A, 0x1EE5A}, {0x1EE5C, 0x1EE5C}, {0x1EE5E, 0x1EE5E},  {0x1EE60, 0x1EE60},
      {0x1EE63, 0x1EE63}, {0x1EE65, 0x1EE66}, {0x1EE6B, 0x1EE6B},  {0x1EE73, 0x1EE73},
      {0x1EE78, 0x1EE78}, {0x1EE7D, 0x1EE7D}, {0x1EE7F, 0x1EE7F},  {0x1EE8A, 0x1EE8A},
      {0x1EE9C, 0x1EEA0}, {0x1EEA4, 0x1EEA4}, {0x1EEAA, 0x1EEAA},  {0x1EEBC, 0x1EEEF},
      {0x1EEF2, 0x1EFFF}, {0x1F02C, 0x1F02F}, {0x1F094, 0x1F09F},  {0x1F0AF, 0x1F0B0},
      {0x1F0C0, 0x1F0C0}, {0x1F0D0, 0x1F0D0}, {0x1F0F6, 0x1F0FF},  {0x1F1AE, 0x1F1E5},
      {0x1F203, 0x1F20F}, {0x1F23C, 0x1F23F}, {0x1F249, 0x1F24F},  {0x1F252, 0x1F25F},
      {0x1F266, 0x1F2FF}, {0x1F6D8, 0x1F6DB}, {0x1F6ED, 0x1F6EF},  {0x1F6FD, 0x1F6FF},
      {0x1F777, 0x1F77A}, {0x1F7DA, 0x1F7DF}, {0x1F7EC, 0x1F7EF},  {0x1F7F1, 0x1F7FF},
      {0x1F80C, 0x1F80F}, {0x1F848, 0x1F84F}, {0x1F85A, 0x1F85F},  {0x1F888, 0x1F88F},
      {0x1F8AE, 0x1F8AF}, {0x1F8BC, 0x1F8BF}, {0x1F8C2, 0x1F8FF},  {0x1FA54, 0x1FA5F},
      {0x1FA6E, 0x1FA6F}, {0x1FA7D, 0x1FA7F}, {0x1FA8A, 0x1FA8E},  {0x1FAC7, 0x1FACD},
      {0x1FADD, 0x1FADE}, {0x1FAEA, 0x1FAEF}, {0x1FAF9, 0x1FAFF},  {0x1FB93, 0x1FB93},
      {0x1FBFA, 0x1FFFF}, {0x2A6E0, 0x2A6FF}, {0x2B73A, 0x2B73F},  {0x2B81E, 0x2B81F},
      {0x2CEA2, 0x2CEAF}, {0x2EBE1, 0x2EBEF}, {0x2EE5E, 0x2F7FF},  {0x2FA1E, 0x2FFFF},
      {0x3134B, 0x3134F}, {0x323B0, 0xE00FF}, {0xE01F0, 0x10FFFF},
  }};
  return CodepointInRanges(cp, kSkippedRanges);
}

void AppendCircleContour(PathBuilder& builder, double cx, double cy, double r, bool clockwise) {
  const double k = r * kCircleKappa;
  if (clockwise) {
    builder.moveTo({cx + r, cy})
        .curveTo({cx + r, cy + k}, {cx + k, cy + r}, {cx, cy + r})
        .curveTo({cx - k, cy + r}, {cx - r, cy + k}, {cx - r, cy})
        .curveTo({cx - r, cy - k}, {cx - k, cy - r}, {cx, cy - r})
        .curveTo({cx + k, cy - r}, {cx + r, cy - k}, {cx + r, cy})
        .closePath();
  } else {
    builder.moveTo({cx + r, cy})
        .curveTo({cx + r, cy - k}, {cx + k, cy - r}, {cx, cy - r})
        .curveTo({cx - k, cy - r}, {cx - r, cy - k}, {cx - r, cy})
        .curveTo({cx - r, cy + k}, {cx - k, cy + r}, {cx, cy + r})
        .curveTo({cx + k, cy + r}, {cx + r, cy + k}, {cx + r, cy})
        .closePath();
  }
}

void AppendPolygonContour(PathBuilder& builder, std::span<const Vector2d> points, bool reverse) {
  if (points.empty()) {
    return;
  }
  if (!reverse) {
    builder.moveTo(points.front());
    for (std::size_t i = 1; i < points.size(); ++i) {
      builder.lineTo(points[i]);
    }
  } else {
    builder.moveTo(points.back());
    for (std::size_t i = points.size() - 1; i > 0; --i) {
      builder.lineTo(points[i - 1]);
    }
  }
  builder.closePath();
}

void AppendSesameContour(PathBuilder& builder, double scale, bool reverse) {
  const std::array<Vector2d, 4> pts = {
      Vector2d{0.18 * scale, -0.44 * scale},
      Vector2d{0.34 * scale, -0.10 * scale},
      Vector2d{-0.18 * scale, 0.44 * scale},
      Vector2d{-0.34 * scale, 0.10 * scale},
  };
  AppendPolygonContour(builder, pts, reverse);
}

TextEmphasisStyle::Kind ResolveConcreteEmphasisKind(TextEmphasisStyle::Kind kind, bool vertical) {
  using Kind = TextEmphasisStyle::Kind;
  if (kind == Kind::FilledAutoShape) {
    return vertical ? Kind::FilledSesame : Kind::FilledCircle;
  }
  if (kind == Kind::OpenAutoShape) {
    return vertical ? Kind::OpenSesame : Kind::OpenCircle;
  }
  return kind;
}

constexpr std::size_t kMaximumEmphasisMarkUtf8Bytes = 64;
constexpr std::size_t kMaximumEmphasisMarkCodepoints = 16;

std::optional<RendererTextMaterializationBudget::Cost> TextOutlinePredecodeCost(
    const FontManager::GlyphOutlineComplexity& complexity) {
  constexpr std::size_t kCommandCopiesPerVertex = 6u;
  constexpr std::size_t kPointCopiesPerVertex = 9u;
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

struct EmphasisOutlineQuery {
  FontHandle font;
  std::span<const RcString> families;
  int weight = 400;
  int style = 0;
  int stretch = 5;
  bool allowSyntheticOblique = true;
  FontVariant fontVariant = FontVariant::Normal;
  FontSynthesisSmallCaps fontSynthesisSmallCaps = FontSynthesisSmallCaps::Auto;
};

EmphasisOutlineQuery ResolveEmphasisOutlineQuery(
    FontHandle fallbackFont, const components::ComputedTextComponent::TextSpan* span,
    std::span<const RcString> fallbackFamilies) {
  EmphasisOutlineQuery query{.font = fallbackFont, .families = fallbackFamilies};
  if (span == nullptr) {
    return query;
  }
  query.weight = span->fontWeight;
  query.style = static_cast<int>(span->fontStyle.faceStyle());
  query.stretch = static_cast<int>(span->fontStretch);
  query.allowSyntheticOblique = span->fontSynthesisStyle == FontSynthesisStyle::Auto ||
                                (span->fontSynthesisStyle == FontSynthesisStyle::ObliqueOnly &&
                                 span->fontStyle.style == FontStyle::Oblique);
  query.fontVariant = span->fontVariant;
  query.fontSynthesisSmallCaps = span->fontSynthesisSmallCaps;
  if (span->emphasis && span->emphasis->customMarkFont) {
    query.font = span->emphasis->customMarkFont;
    query.families = {};
    return query;
  }
  if (!span->fontFamilyList().empty()) {
    query.families = span->fontFamilyList();
  }
  return query;
}

Path BuildEmphasisStringMark(const RcString& text, double markSize, FontHandle font,
                             const TextEngine& engine,
                             const components::ComputedTextComponent::TextSpan* span,
                             std::span<const RcString> fallbackFamilies,
                             const FontVariationSettings* variations,
                             const TextEngine::ShapedTextOutlineBudget& outlineBudget) {
  if (text.empty() || !font) {
    return Path();
  }
  const std::string_view firstGrapheme = FirstEmphasisGraphemeSlice(text);
  if (firstGrapheme.empty()) {
    return Path();
  }
  const EmphasisOutlineQuery query = ResolveEmphasisOutlineQuery(font, span, fallbackFamilies);
  Path outline =
      engine
          .shapedTextOutlineResultWithFallback(
              query.font, static_cast<float>(markSize), firstGrapheme, query.families, query.weight,
              query.style, query.stretch, outlineBudget, variations, query.allowSyntheticOblique,
              query.fontVariant, query.fontSynthesisSmallCaps)
          .outline;
  if (outline.empty()) {
    return Path();
  }
  const Box2d bounds = outline.bounds();
  const Vector2d center = (bounds.topLeft + bounds.bottomRight) * 0.5;
  return outline.transformed(Transform2d::Translate(-center.x, -center.y));
}

bool MatchesEmphasisPaddingVariations(const FontVariationSettings& cached,
                                      const FontVariationSettings* requested) {
  return requested == nullptr ? cached.empty() : cached == *requested;
}

bool MatchesEmphasisPaddingEntry(const EmphasisPaddingCache::Entry& entry, const RcString& text,
                                 double fontSizePx, const EmphasisOutlineQuery& query,
                                 const FontVariationSettings* variations) {
  const auto key = std::tie(entry.fontSizePx, entry.font, entry.weight, entry.style, entry.stretch,
                            entry.allowSyntheticOblique, entry.fontVariant,
                            entry.fontSynthesisSmallCaps, entry.text);
  const auto target =
      std::tie(fontSizePx, query.font, query.weight, query.style, query.stretch,
               query.allowSyntheticOblique, query.fontVariant, query.fontSynthesisSmallCaps, text);
  return key == target && std::ranges::equal(entry.families, query.families) &&
         MatchesEmphasisPaddingVariations(entry.variations, variations);
}

double ComputeEmphasisMarkPadding(const Path& mark, double defaultPad) {
  if (mark.empty()) {
    return defaultPad;
  }
  const Box2d bounds = mark.bounds();
  const double halfExtent =
      std::max(std::max(std::abs(bounds.topLeft.x), std::abs(bounds.bottomRight.x)),
               std::max(std::abs(bounds.topLeft.y), std::abs(bounds.bottomRight.y)));
  return std::max(defaultPad, defaultPad + halfExtent);
}

std::optional<double> FindCachedEmphasisPadding(const EmphasisPaddingCache& cache,
                                                const RcString& text, double fontSizePx,
                                                const EmphasisOutlineQuery& query,
                                                const FontVariationSettings* variations) {
  for (const EmphasisPaddingCache::Entry& entry : cache.entries) {
    if (MatchesEmphasisPaddingEntry(entry, text, fontSizePx, query, variations)) {
      return entry.padding;
    }
  }
  return std::nullopt;
}

void StoreCachedEmphasisPadding(EmphasisPaddingCache& cache, const RcString& text,
                                double fontSizePx, const EmphasisOutlineQuery& query,
                                const FontVariationSettings* variations, double padding) {
  if (cache.entries.size() >= EmphasisPaddingCache::kMaximumEntries) {
    return;
  }
  EmphasisPaddingCache::Entry entry{
      .text = text,
      .font = query.font,
      .fontSizePx = fontSizePx,
      .weight = query.weight,
      .style = query.style,
      .stretch = query.stretch,
      .allowSyntheticOblique = query.allowSyntheticOblique,
      .fontVariant = query.fontVariant,
      .fontSynthesisSmallCaps = query.fontSynthesisSmallCaps,
      .padding = padding,
  };
  if (variations != nullptr) {
    entry.variations = *variations;
  }
  entry.families.assign(query.families.begin(), query.families.end());
  cache.entries.push_back(std::move(entry));
}

double MeasureTextEmphasisPaddingImpl(const TextEmphasisStyle& style, double fontSizePx,
                                      FontHandle font, const TextEngine& engine,
                                      const components::ComputedTextComponent::TextSpan* span,
                                      std::span<const RcString> fallbackFamilies,
                                      const FontVariationSettings* variations,
                                      const TextEngine::ShapedTextOutlineBudget& outlineBudget,
                                      EmphasisPaddingCache* cache) {
  if (style.kind == TextEmphasisStyle::Kind::None || !std::isfinite(fontSizePx) ||
      fontSizePx <= 0.0) {
    return 0.0;
  }
  const double defaultPad = fontSizePx * 1.4;
  if (style.kind != TextEmphasisStyle::Kind::String || !font) {
    return defaultPad;
  }
  const EmphasisOutlineQuery query = ResolveEmphasisOutlineQuery(font, span, fallbackFamilies);
  if (cache != nullptr) {
    if (const std::optional<double> cached =
            FindCachedEmphasisPadding(*cache, style.text, fontSizePx, query, variations)) {
      return *cached;
    }
  }
  std::size_t localWork = Path::kMaximumGeometryQueryWork;
  TextEngine::ShapedTextOutlineBudget effectiveBudget = outlineBudget;
  effectiveBudget.remainingWork = cache != nullptr ? &cache->remainingWork : &localWork;
  if (*effectiveBudget.remainingWork == 0) {
    return defaultPad;
  }
  const Path mark = BuildEmphasisStringMark(style.text, fontSizePx * 0.5, font, engine, span,
                                            fallbackFamilies, variations, effectiveBudget);
  const double padding = ComputeEmphasisMarkPadding(mark, defaultPad);
  if (cache != nullptr) {
    StoreCachedEmphasisPadding(*cache, style.text, fontSizePx, query, variations, padding);
  }
  return padding;
}

bool AppendCircleEmphasisMark(PathBuilder& builder, TextEmphasisStyle::Kind kind, double markSize) {
  using Kind = TextEmphasisStyle::Kind;
  struct Ring {
    double radius;
    bool clockwise;
  };
  static constexpr Ring kFilledDot[] = {{0.22, true}};
  static constexpr Ring kOpenDot[] = {{0.22, true}, {0.13, false}};
  static constexpr Ring kFilledCircle[] = {{0.36, true}};
  static constexpr Ring kOpenCircle[] = {{0.36, true}, {0.25, false}};
  static constexpr Ring kFilledDouble[] = {{0.38, true}, {0.30, false}, {0.20, true}};
  static constexpr Ring kOpenDouble[] = {{0.38, true}, {0.31, false}, {0.21, true}, {0.14, false}};
  struct Entry {
    Kind kind;
    std::span<const Ring> rings;
  };
  static constexpr std::array<Entry, 6> kEntries{{
      {Kind::FilledDot, kFilledDot},
      {Kind::OpenDot, kOpenDot},
      {Kind::FilledCircle, kFilledCircle},
      {Kind::OpenCircle, kOpenCircle},
      {Kind::FilledDoubleCircle, kFilledDouble},
      {Kind::OpenDoubleCircle, kOpenDouble},
  }};
  for (const Entry& entry : kEntries) {
    if (entry.kind == kind) {
      for (const Ring& ring : entry.rings) {
        AppendCircleContour(builder, 0, 0, ring.radius * markSize, ring.clockwise);
      }
      return true;
    }
  }
  return false;
}

void AppendPolygonEmphasisMark(PathBuilder& builder, TextEmphasisStyle::Kind kind,
                               double markSize) {
  using Kind = TextEmphasisStyle::Kind;
  const std::array<Vector2d, 3> outerTriangle = {
      Vector2d{0.0, -0.36 * markSize},
      Vector2d{0.36 * markSize, 0.28 * markSize},
      Vector2d{-0.36 * markSize, 0.28 * markSize},
  };
  const std::array<Vector2d, 3> innerTriangle = {
      Vector2d{0.0, -0.18 * markSize},
      Vector2d{0.20 * markSize, 0.19 * markSize},
      Vector2d{-0.20 * markSize, 0.19 * markSize},
  };
  if (kind == Kind::FilledTriangle) {
    AppendPolygonContour(builder, outerTriangle, false);
  } else if (kind == Kind::OpenTriangle) {
    AppendPolygonContour(builder, outerTriangle, false);
    AppendPolygonContour(builder, innerTriangle, true);
  } else if (kind == Kind::FilledSesame) {
    AppendSesameContour(builder, markSize, false);
  } else if (kind == Kind::OpenSesame) {
    AppendSesameContour(builder, markSize, false);
    AppendSesameContour(builder, markSize * 0.62, true);
  }
}

Path BuildEmphasisMarkPath(const TextEmphasisStyle& style, bool vertical, double markSize,
                           FontHandle font, const TextEngine& engine,
                           const components::ComputedTextComponent::TextSpan* span,
                           std::span<const RcString> fallbackFamilies,
                           const FontVariationSettings* variations,
                           const TextEngine::ShapedTextOutlineBudget& outlineBudget) {
  const TextEmphasisStyle::Kind kind = ResolveConcreteEmphasisKind(style.kind, vertical);
  if (kind == TextEmphasisStyle::Kind::String) {
    return BuildEmphasisStringMark(style.text, markSize, font, engine, span, fallbackFamilies,
                                   variations, outlineBudget);
  }
  if (kind == TextEmphasisStyle::Kind::None) {
    return Path();
  }
  PathBuilder builder;
  if (!AppendCircleEmphasisMark(builder, kind, markSize)) {
    AppendPolygonEmphasisMark(builder, kind, markSize);
  }
  return builder.build();
}

bool IsSpaceSeparatorCodepoint(char32_t cp) {
  return cp == 0x0020 || cp == 0x00A0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
         cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

struct GraphemeSpan {
  std::size_t start = 0;
  std::size_t end = 0;
  char32_t firstCodepoint = U'x';
  bool skipEmphasis = false;
  bool blocked = false;
  bool hasCombined = false;
  bool emitted = false;
  double minStart = 0.0;
  double maxEnd = 0.0;
  double originX = 0.0;
  double originY = 0.0;
  TextGlyph combinedGlyph;
};

struct ClusterSpanInfo {
  uint32_t cluster = 0;
  std::size_t visibleGlyphCount = 0;
  std::size_t firstGrapheme = 0;
  std::size_t graphemeCount = 0;
};

struct EmphasisClusterData {
  std::vector<GraphemeSpan> graphemes;
  std::vector<ClusterSpanInfo> clusters;
};

bool IsEmphasisGlyphVisible(const TextGlyph& glyph, bool vertical, bool onPath) {
  return vertical && !onPath ? (glyph.glyphIndex != 0 && glyph.yAdvance != 0.0)
                             : DecorationGlyphVisible(glyph);
}

std::optional<std::size_t> FindClusterSpanIndex(uint32_t cluster,
                                                std::span<const ClusterSpanInfo> clusterInfo) {
  const auto cur = std::lower_bound(
      clusterInfo.begin(), clusterInfo.end(), cluster,
      [](const ClusterSpanInfo& entry, uint32_t value) { return entry.cluster < value; });
  if (cur == clusterInfo.end() || cur->cluster != cluster) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(cur - clusterInfo.begin());
}

std::vector<GraphemeSpan> SegmentGraphemeSpans(std::string_view text) {
  std::vector<GraphemeSpan> spans;
  GraphemeBreaker breaker;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const auto [codepoint, byteCount] = Utf8::NextCodepoint(text.substr(offset));
    if (byteCount <= 0) {
      break;
    }
    const auto step = static_cast<std::size_t>(byteCount);
    if (breaker.breakBefore(codepoint) || spans.empty()) {
      spans.push_back({.start = offset,
                       .end = offset + step,
                       .firstCodepoint = codepoint,
                       .skipEmphasis = ShouldSkipEmphasisCodepoint(codepoint)});
    } else {
      spans.back().end = offset + step;
      // SPEC: CSS Text Decoration 3 section 3.1 keeps marks on spaces combined with combining
      // characters (unlike bare space separators).
      if (spans.back().skipEmphasis && IsSpaceSeparatorCodepoint(spans.back().firstCodepoint) &&
          !ShouldSkipEmphasisCodepoint(codepoint)) {
        spans.back().skipEmphasis = false;
      }
    }
    offset += step;
  }
  return spans;
}

std::pair<std::size_t, std::size_t> FindOverlappingGraphemeRange(
    std::size_t start, std::size_t end, std::span<const GraphemeSpan> graphemes) {
  if (graphemes.empty() || start >= end) {
    return {0, 0};
  }
  const auto firstIt = std::upper_bound(
      graphemes.begin(), graphemes.end(), start,
      [](std::size_t value, const GraphemeSpan& span) { return value < span.end; });
  const auto first = static_cast<std::size_t>(firstIt - graphemes.begin());
  std::size_t last = first;
  while (last < graphemes.size() && graphemes[last].start < end) {
    ++last;
  }
  return {first, last - first};
}

void UnionNormalizedInterval(double a, double b, double& minStart, double& maxEnd) {
  minStart = std::min(minStart, std::min(a, b));
  maxEnd = std::max(maxEnd, std::max(a, b));
}

void ApplyVerticalClusterBounds(GraphemeSpan& entry, const TextGlyph& glyph) {
  const double inlineOffset = glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
  const double start = glyph.yPosition - inlineOffset;
  UnionNormalizedInterval(start, start + glyph.yAdvance, entry.minStart, entry.maxEnd);
  const double baseOffset =
      entry.combinedGlyph.verticalInlineOffset.value_or(entry.combinedGlyph.verticalOriginOffset);
  const bool negative = entry.combinedGlyph.yAdvance < 0.0;
  entry.combinedGlyph.yPosition = (negative ? entry.maxEnd : entry.minStart) + baseOffset;
  entry.combinedGlyph.yAdvance =
      negative ? (entry.minStart - entry.maxEnd) : (entry.maxEnd - entry.minStart);
}

void ApplyHorizontalClusterBounds(GraphemeSpan& entry, const TextGlyph& glyph, bool onPath) {
  if (!onPath) {
    UnionNormalizedInterval(glyph.xPosition, glyph.xPosition + glyph.xAdvance, entry.minStart,
                            entry.maxEnd);
    const bool negative = entry.combinedGlyph.xAdvance < 0.0;
    entry.combinedGlyph.xPosition = negative ? entry.maxEnd : entry.minStart;
    entry.combinedGlyph.xAdvance =
        negative ? (entry.minStart - entry.maxEnd) : (entry.maxEnd - entry.minStart);
    return;
  }
  const double rad = entry.combinedGlyph.rotateDegrees * MathConstants<double>::kDegToRad;
  const double ux = std::cos(rad);
  const double uy = std::sin(rad);
  const double projStart =
      (glyph.xPosition - entry.originX) * ux + (glyph.yPosition - entry.originY) * uy;
  UnionNormalizedInterval(projStart, projStart + glyph.xAdvance, entry.minStart, entry.maxEnd);
  const bool negative = entry.combinedGlyph.xAdvance < 0.0;
  const double start = negative ? entry.maxEnd : entry.minStart;
  entry.combinedGlyph.xPosition = entry.originX + start * ux;
  entry.combinedGlyph.yPosition = entry.originY + start * uy;
  entry.combinedGlyph.xAdvance =
      negative ? (entry.minStart - entry.maxEnd) : (entry.maxEnd - entry.minStart);
}

void InitClusterBounds(GraphemeSpan& entry, const TextGlyph& glyph, bool vertical, bool onPath) {
  entry.hasCombined = true;
  entry.combinedGlyph = glyph;
  if (vertical && !onPath) {
    const double inlineOffset = glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
    const double start = glyph.yPosition - inlineOffset;
    entry.minStart = std::min(start, start + glyph.yAdvance);
    entry.maxEnd = std::max(start, start + glyph.yAdvance);
  } else if (!vertical && onPath) {
    entry.originX = glyph.xPosition;
    entry.originY = glyph.yPosition;
    entry.minStart = std::min(0.0, glyph.xAdvance);
    entry.maxEnd = std::max(0.0, glyph.xAdvance);
  } else if (!vertical) {
    entry.minStart = std::min(glyph.xPosition, glyph.xPosition + glyph.xAdvance);
    entry.maxEnd = std::max(glyph.xPosition, glyph.xPosition + glyph.xAdvance);
  }
}

void MergeGlyphIntoBounds(GraphemeSpan& entry, const TextGlyph& glyph, bool vertical, bool onPath) {
  if (!entry.hasCombined) {
    InitClusterBounds(entry, glyph, vertical, onPath);
    return;
  }
  if (vertical && !onPath) {
    ApplyVerticalClusterBounds(entry, glyph);
  } else if (vertical) {
    entry.combinedGlyph.xAdvance += glyph.xAdvance;
  } else {
    ApplyHorizontalClusterBounds(entry, glyph, onPath);
  }
}

void MapClustersToGraphemes(std::size_t textSize, EmphasisClusterData& data) {
  for (std::size_t i = 0; i + 1 < data.clusters.size(); ++i) {
    ClusterSpanInfo& entry = data.clusters[i];
    const std::size_t endOffset = std::min<std::size_t>(data.clusters[i + 1].cluster, textSize);
    const auto [first, count] =
        FindOverlappingGraphemeRange(entry.cluster, endOffset, data.graphemes);
    entry.firstGrapheme = first;
    entry.graphemeCount = count;
    if (count > 1) {
      for (std::size_t k = 0; k < count; ++k) {
        data.graphemes[first + k].blocked = true;
      }
    }
  }
}

void PopulateClusterAggregates(const TextRun& run, std::size_t textSize, EmphasisClusterData& data,
                               std::size_t clusterBaseOffset) {
  MapClustersToGraphemes(textSize, data);
  const bool vertical = isVertical(run.writingMode);
  for (const TextGlyph& glyph : run.glyphs) {
    if (!IsEmphasisGlyphVisible(glyph, vertical, run.onPath)) {
      continue;
    }
    if (clusterBaseOffset >= textSize || glyph.cluster >= textSize - clusterBaseOffset) {
      continue;
    }
    const auto idx = FindClusterSpanIndex(static_cast<uint32_t>(glyph.cluster + clusterBaseOffset),
                                          data.clusters);
    if (!idx) {
      continue;
    }
    ClusterSpanInfo& cluster = data.clusters[*idx];
    ++cluster.visibleGlyphCount;
    if (cluster.graphemeCount == 1 && !data.graphemes[cluster.firstGrapheme].blocked) {
      MergeGlyphIntoBounds(data.graphemes[cluster.firstGrapheme], glyph, vertical, run.onPath);
    }
  }
}

EmphasisClusterData CollectEmphasisClusterData(const TextRun& run, std::string_view spanText,
                                               std::span<const std::size_t> externalClusterBounds,
                                               std::size_t clusterBaseOffset) {
  EmphasisClusterData data;
  if (spanText.empty()) {
    return data;
  }
  const std::size_t textSize = spanText.size();
  data.graphemes = SegmentGraphemeSpans(spanText);
  std::vector<uint32_t> clusters;
  clusters.reserve(run.glyphs.size() + externalClusterBounds.size());
  for (const TextGlyph& glyph : run.glyphs) {
    if (clusterBaseOffset < textSize && glyph.cluster < textSize - clusterBaseOffset) {
      clusters.push_back(static_cast<uint32_t>(glyph.cluster + clusterBaseOffset));
    }
  }
  for (const std::size_t boundary : externalClusterBounds) {
    if (boundary < textSize) {
      clusters.push_back(static_cast<uint32_t>(boundary));
    }
  }
  std::sort(clusters.begin(), clusters.end());
  data.clusters.reserve(clusters.size() + 1);
  for (const uint32_t cluster : clusters) {
    if (data.clusters.empty() || data.clusters.back().cluster != cluster) {
      data.clusters.push_back({.cluster = cluster});
    }
  }
  data.clusters.push_back({.cluster = static_cast<uint32_t>(textSize)});
  PopulateClusterAggregates(run, textSize, data, clusterBaseOffset);
  return data;
}

std::vector<std::uint8_t> EmphasisUnitsForGlyph(const TextGlyph& glyph, std::string_view spanText,
                                                const EmphasisClusterData& clusterData,
                                                std::size_t clusterBaseOffset) {
  if (spanText.empty() || clusterBaseOffset >= spanText.size() ||
      glyph.cluster >= spanText.size() - clusterBaseOffset) {
    return {0};
  }
  const auto idx = FindClusterSpanIndex(static_cast<uint32_t>(glyph.cluster + clusterBaseOffset),
                                        clusterData.clusters);
  if (!idx) {
    return {0};
  }
  const ClusterSpanInfo& cluster = clusterData.clusters[*idx];
  std::vector<std::uint8_t> skipUnits;
  skipUnits.reserve(cluster.graphemeCount);
  for (std::size_t k = 0; k < cluster.graphemeCount; ++k) {
    const GraphemeSpan& grapheme = clusterData.graphemes[cluster.firstGrapheme + k];
    if (grapheme.start < clusterBaseOffset) {
      continue;
    }
    skipUnits.push_back(grapheme.skipEmphasis ? 1 : 0);
  }
  // INVARIANT: Keep 1 mark per visible glyph when shaping splits a cluster into advancing glyphs;
  // zero-advance combining glyphs do not consume grapheme units.
  if (skipUnits.size() > 1 && cluster.visibleGlyphCount > 1) {
    skipUnits.resize(1);
  }
  return skipUnits;
}

Transform2d VerticalPathEmphasisTransform(const TextGlyph& glyph, bool right, double halfEm,
                                          double markSize, double advanceFraction) {
  const double segmentRotationDeg = glyph.rotateDegrees + (glyph.sideways ? 0.0 : 90.0);
  const double segmentRotationRad = segmentRotationDeg * MathConstants<double>::kDegToRad;
  const double cosA = std::cos(segmentRotationRad);
  const double sinA = std::sin(segmentRotationRad);
  const double inlineOffset = glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
  const double crossOffset = glyph.verticalCrossOffset;
  const double originX = glyph.xPosition - (inlineOffset * cosA + crossOffset * sinA);
  const double originY = glyph.yPosition - (inlineOffset * sinA - crossOffset * cosA);
  const double normalOffset = right ? -(halfEm + markSize * 0.6) : (halfEm + markSize * 0.6);
  return Transform2d::Translate(glyph.xAdvance * advanceFraction, normalOffset) *
         Transform2d::Rotate(segmentRotationRad) * Transform2d::Translate(originX, originY);
}

Vector2d EmphasisMarkCenter(const TextGlyph& glyph, bool vertical, bool over, bool right,
                            double ascent, double descent, double markSize,
                            double advanceFraction) {
  if (!vertical) {
    return {glyph.xPosition + glyph.xAdvance * advanceFraction,
            over ? (glyph.yPosition - ascent - markSize * 0.6)
                 : (glyph.yPosition - descent + markSize * 0.6)};
  }
  const double halfEm = (ascent - descent) * 0.5;
  const double glyphCenterX = glyph.xPosition - glyph.verticalCrossOffset;
  const double inlineOffset = glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
  return {
      right ? (glyphCenterX + halfEm + markSize * 0.6) : (glyphCenterX - halfEm - markSize * 0.6),
      glyph.yPosition - inlineOffset + glyph.yAdvance * advanceFraction};
}

Transform2d EmphasisMarkTransform(const TextGlyph& glyph, Vector2d center, bool vertical) {
  Transform2d localFromMark = Transform2d::Translate(center.x, center.y);
  if (glyph.rotateDegrees != 0.0 && !vertical) {
    localFromMark = localFromMark * Transform2d::Translate(-glyph.xPosition, -glyph.yPosition) *
                    Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kDegToRad) *
                    Transform2d::Translate(glyph.xPosition, glyph.yPosition);
  }
  return localFromMark;
}

bool CanEmitTextEmphasis(const TextRun& run, const components::ResolvedTextEmphasis& emphasis,
                         float fontSize) {
  return emphasis.style.kind != TextEmphasisStyle::Kind::None && !run.glyphs.empty() && run.font &&
         fontSize > 0.0f && std::isfinite(fontSize);
}

struct EmphasisPlacementContext {
  const Path* mark = nullptr;
  std::size_t markPoints = 1;
  bool vertical = false;
  bool onPath = false;
  bool over = true;
  bool right = true;
  double ascent = 0.0;
  double descent = 0.0;
  double halfEm = 0.0;
  double markSize = 0.0;
  std::string_view spanText;
  EmphasisClusterData* clusterData = nullptr;
  std::size_t clusterBaseOffset = 0;
};

void EmitValidEmphasisMark(const Path& mark, const Transform2d& localFromMark,
                           const std::function<void(const Path&)>& emit) {
  const Path placed = mark.transformed(localFromMark);
  if (std::all_of(placed.points().begin(), placed.points().end(), [](const Vector2d& point) {
        return ValidDecorationCoordinate(point.x) && ValidDecorationCoordinate(point.y);
      })) {
    emit(placed);
  }
}

bool EmitUnitMarkList(const TextGlyph& glyph, std::span<const std::uint8_t> skipUnits,
                      const EmphasisPlacementContext& ctx, std::size_t& remainingWork,
                      const std::function<void(const Path&)>& emit) {
  for (std::size_t unitIndex = 0; unitIndex < skipUnits.size(); ++unitIndex) {
    if (!ctx.spanText.empty() && skipUnits[unitIndex] != 0) {
      continue;
    }
    if (!ChargeDecorationWork(ctx.markPoints, remainingWork)) {
      return false;
    }
    const double fraction =
        (static_cast<double>(unitIndex) + 0.5) / static_cast<double>(skipUnits.size());
    const Transform2d localFromMark =
        ctx.vertical && ctx.onPath
            ? VerticalPathEmphasisTransform(glyph, ctx.right, ctx.halfEm, ctx.markSize, fraction)
            : EmphasisMarkTransform(
                  glyph,
                  EmphasisMarkCenter(glyph, ctx.vertical, ctx.over, ctx.right, ctx.ascent,
                                     ctx.descent, ctx.markSize, fraction),
                  ctx.vertical);
    EmitValidEmphasisMark(*ctx.mark, localFromMark, emit);
  }
  return true;
}

std::optional<GraphemeSpan*> FindSingleGraphemeForGlyph(const TextGlyph& glyph,
                                                        const EmphasisPlacementContext& ctx) {
  if (ctx.spanText.empty() || ctx.clusterData == nullptr ||
      ctx.clusterBaseOffset >= ctx.spanText.size() ||
      glyph.cluster >= ctx.spanText.size() - ctx.clusterBaseOffset) {
    return std::nullopt;
  }
  const auto effectiveCluster = static_cast<uint32_t>(glyph.cluster + ctx.clusterBaseOffset);
  const auto idx = FindClusterSpanIndex(effectiveCluster, ctx.clusterData->clusters);
  if (!idx || ctx.clusterData->clusters[*idx].graphemeCount != 1) {
    return std::nullopt;
  }
  GraphemeSpan& entry = ctx.clusterData->graphemes[ctx.clusterData->clusters[*idx].firstGrapheme];
  return entry.blocked ? std::nullopt : std::optional<GraphemeSpan*>(&entry);
}

bool EmitEmphasisUnitsForGlyph(const TextGlyph& glyph, const EmphasisPlacementContext& ctx,
                               std::size_t& remainingWork,
                               const std::function<void(const Path&)>& emit) {
  if (!IsEmphasisGlyphVisible(glyph, ctx.vertical, ctx.onPath)) {
    return true;
  }
  if (const std::optional<GraphemeSpan*> single = FindSingleGraphemeForGlyph(glyph, ctx)) {
    GraphemeSpan& entry = **single;
    if (entry.start < ctx.clusterBaseOffset || entry.emitted) {
      return true;
    }
    entry.emitted = true;
    const std::array<std::uint8_t, 1> singleUnit{entry.skipEmphasis ? std::uint8_t{1}
                                                                    : std::uint8_t{0}};
    return EmitUnitMarkList(entry.combinedGlyph, singleUnit, ctx, remainingWork, emit);
  }
  const std::vector<std::uint8_t> units =
      ctx.clusterData != nullptr
          ? EmphasisUnitsForGlyph(glyph, ctx.spanText, *ctx.clusterData, ctx.clusterBaseOffset)
          : std::vector<std::uint8_t>{0};
  return EmitUnitMarkList(glyph, units, ctx, remainingWork, emit);
}

}  // namespace

std::string_view FirstEmphasisGraphemeSlice(std::string_view text) {
  GraphemeBreaker breaker;
  std::size_t offset = 0;
  std::size_t codepoints = 0;
  bool started = false;
  while (offset < text.size()) {
    const auto [codepoint, byteCount] = Utf8::NextCodepoint(text.substr(offset));
    if (byteCount <= 0) {
      break;
    }
    if (breaker.breakBefore(codepoint) && started) {
      break;
    }
    const auto nextSize = static_cast<std::size_t>(byteCount);
    if (codepoints >= kMaximumEmphasisMarkCodepoints ||
        nextSize > kMaximumEmphasisMarkUtf8Bytes - offset) {
      return {};
    }
    started = true;
    ++codepoints;
    offset += nextSize;
  }
  return text.substr(0, offset);
}

TextEngine::ShapedTextOutlineBudget MakeTextOutlineBudget(
    RendererTextMaterializationBudget& budget) {
  return TextEngine::ShapedTextOutlineBudget{
      .admitGlyph =
          [&budget](FontHandle, int,
                    const std::optional<FontManager::GlyphOutlineComplexity>& complexity,
                    bool isTrustedFont) {
            if (budget.rejected()) {
              return false;
            }
            if (complexity.has_value()) {
              const auto cost = TextOutlinePredecodeCost(*complexity);
              return cost.has_value() && budget.reserve(*cost);
            }
            if (!isTrustedFont) {
              budget.reject();
              return false;
            }
            return true;
          },
      .admitOutline =
          [&budget](const Path& path) {
            if (path.empty()) {
              return true;
            }
            const std::optional<std::size_t> retainedBytes = path.retainedBytes();
            if (!retainedBytes.has_value() ||
                path.commands().size() > std::numeric_limits<std::size_t>::max() / 2u ||
                path.points().size() > std::numeric_limits<std::size_t>::max() / 2u ||
                *retainedBytes > std::numeric_limits<std::size_t>::max() / 2u) {
              budget.reject();
              return false;
            }
            return budget.reserve({.uniqueOutlines = 1,
                                   .commands = path.commands().size() * 2u,
                                   .points = path.points().size() * 2u,
                                   .bytes = *retainedBytes * 2u});
          },
  };
}

namespace {

std::string_view SafeEmphasisSpanText(const components::ComputedTextComponent::TextSpan& span) {
  return span.start <= span.end && span.end <= span.text.size()
             ? std::string_view(span.text.data() + span.start, span.end - span.start)
             : std::string_view();
}

std::pair<std::size_t, std::size_t> FindJointlyShapedRunRange(
    std::span<const TextRun> runs,
    std::span<const components::ComputedTextComponent::TextSpan> spans, std::size_t runIndex) {
  std::size_t chainStart = runIndex;
  while (chainStart > 0 && runs[chainStart].shapedWithPreviousRun) {
    --chainStart;
  }
  std::size_t chainEnd = runIndex + 1;
  while (chainEnd < runs.size() && chainEnd < spans.size() &&
         runs[chainEnd].shapedWithPreviousRun) {
    ++chainEnd;
  }
  return {chainStart, chainEnd};
}

bool AppendCrossSpanEmphasisRange(
    std::span<const TextRun> runs,
    std::span<const components::ComputedTextComponent::TextSpan> spans, std::size_t chainStart,
    std::size_t chainEnd, std::size_t runIndex, std::string& storage,
    std::vector<std::size_t>& externalClusterBounds, std::size_t* clusterBaseOffset) {
  constexpr std::size_t kMaximumCombinedEmphasisBytes = 16384;
  storage.clear();
  for (std::size_t idx = chainStart; idx < chainEnd; ++idx) {
    const std::string_view partText = SafeEmphasisSpanText(spans[idx]);
    if (partText.size() > kMaximumCombinedEmphasisBytes - storage.size()) {
      storage.clear();
      externalClusterBounds.clear();
      if (clusterBaseOffset != nullptr) {
        *clusterBaseOffset = 0;
      }
      return false;
    }
    const std::size_t offset = storage.size();
    storage.append(partText);
    if (idx == runIndex) {
      if (clusterBaseOffset != nullptr) {
        *clusterBaseOffset = offset;
      }
    } else {
      for (const TextGlyph& glyph : runs[idx].glyphs) {
        externalClusterBounds.push_back(offset + glyph.cluster);
      }
    }
  }
  return true;
}

}  // namespace

std::string_view ResolveCrossSpanEmphasisText(
    std::span<const TextRun> runs,
    std::span<const components::ComputedTextComponent::TextSpan> spans, std::size_t runIndex,
    std::string& storage, std::vector<std::size_t>& externalClusterBounds,
    std::size_t* clusterBaseOffset) {
  externalClusterBounds.clear();
  if (clusterBaseOffset != nullptr) {
    *clusterBaseOffset = 0;
  }
  if (runIndex >= spans.size()) {
    return {};
  }
  const std::string_view ownText = SafeEmphasisSpanText(spans[runIndex]);
  if (runIndex >= runs.size()) {
    return ownText;
  }
  const auto [chainStart, chainEnd] = FindJointlyShapedRunRange(runs, spans, runIndex);
  if (chainStart == runIndex && chainEnd == runIndex + 1) {
    return ownText;
  }
  constexpr std::size_t kMaximumCombinedEmphasisBytes = 16384;
  if (ownText.size() > kMaximumCombinedEmphasisBytes ||
      !AppendCrossSpanEmphasisRange(runs, spans, chainStart, chainEnd, runIndex, storage,
                                    externalClusterBounds, clusterBaseOffset)) {
    return ownText;
  }
  return storage;
}

struct EmphasisChainData {
  std::size_t chainStart = 0;
  std::size_t chainEnd = 0;
  bool exceededLimit = false;
  const TextRun* cachedRunsData = nullptr;
  std::size_t cachedRunsSize = 0;
  std::size_t lastRunIndex = 0;
  std::string combinedText;
  std::vector<std::size_t> baseOffsets;
  EmphasisClusterData clusterData;
  std::vector<std::size_t> touchedClusters;
  std::vector<std::size_t> touchedGraphemes;
};

CrossSpanEmphasisCache::CrossSpanEmphasisCache() = default;
CrossSpanEmphasisCache::~CrossSpanEmphasisCache() = default;
CrossSpanEmphasisCache::CrossSpanEmphasisCache(CrossSpanEmphasisCache&&) noexcept = default;
CrossSpanEmphasisCache& CrossSpanEmphasisCache::operator=(CrossSpanEmphasisCache&&) noexcept =
    default;

namespace {

constexpr std::size_t kMaximumEmphasisChainBytes = 16384;

void ResetTouchedChainAggregates(EmphasisChainData& chain) {
  for (const std::size_t clusterIdx : chain.touchedClusters) {
    chain.clusterData.clusters[clusterIdx].visibleGlyphCount = 0;
  }
  for (const std::size_t graphemeIdx : chain.touchedGraphemes) {
    GraphemeSpan& entry = chain.clusterData.graphemes[graphemeIdx];
    entry.hasCombined = false;
    entry.emitted = false;
    entry.minStart = 0.0;
    entry.maxEnd = 0.0;
  }
  chain.touchedClusters.clear();
  chain.touchedGraphemes.clear();
}

void BuildChainClusterTable(std::span<const TextRun> runs, EmphasisChainData& chain) {
  const std::size_t textSize = chain.combinedText.size();
  chain.clusterData.graphemes = SegmentGraphemeSpans(chain.combinedText);
  std::vector<uint32_t> clusters;
  for (std::size_t idx = chain.chainStart; idx < chain.chainEnd; ++idx) {
    const std::size_t offset = chain.baseOffsets[idx - chain.chainStart];
    for (const TextGlyph& glyph : runs[idx].glyphs) {
      if (offset < textSize && glyph.cluster < textSize - offset) {
        clusters.push_back(static_cast<uint32_t>(offset + glyph.cluster));
      }
    }
  }
  std::sort(clusters.begin(), clusters.end());
  chain.clusterData.clusters.clear();
  chain.clusterData.clusters.reserve(clusters.size() + 1);
  for (const uint32_t cluster : clusters) {
    if (chain.clusterData.clusters.empty() ||
        chain.clusterData.clusters.back().cluster != cluster) {
      chain.clusterData.clusters.push_back({.cluster = cluster});
    }
  }
  chain.clusterData.clusters.push_back({.cluster = static_cast<uint32_t>(textSize)});
  MapClustersToGraphemes(textSize, chain.clusterData);
}

bool PopulateChainTextAndOffsets(std::span<const components::ComputedTextComponent::TextSpan> spans,
                                 EmphasisChainData& chain) {
  chain.combinedText.clear();
  chain.baseOffsets.clear();
  chain.baseOffsets.reserve(chain.chainEnd - chain.chainStart);
  for (std::size_t idx = chain.chainStart; idx < chain.chainEnd; ++idx) {
    const std::string_view partText = SafeEmphasisSpanText(spans[idx]);
    if (partText.size() > kMaximumEmphasisChainBytes - chain.combinedText.size()) {
      chain.combinedText.clear();
      chain.baseOffsets.clear();
      chain.exceededLimit = true;
      return false;
    }
    chain.baseOffsets.push_back(chain.combinedText.size());
    chain.combinedText.append(partText);
  }
  return true;
}

void ResetChainEmittedFlags(EmphasisChainData& chain) {
  for (const std::size_t graphemeIdx : chain.touchedGraphemes) {
    chain.clusterData.graphemes[graphemeIdx].emitted = false;
  }
}

void PopulateChainRunAggregates(const TextRun& run, std::size_t baseOffset,
                                EmphasisChainData& chain);

bool MatchesCachedChain(const CrossSpanEmphasisCache& cache, std::span<const TextRun> runs,
                        std::size_t runIndex) {
  return cache.data && runIndex >= cache.data->chainStart && runIndex < cache.data->chainEnd &&
         cache.data->cachedRunsData == runs.data() && cache.data->cachedRunsSize == runs.size();
}

EmphasisChainData& EnsureEmphasisChainData(
    std::span<const TextRun> runs,
    std::span<const components::ComputedTextComponent::TextSpan> spans, std::size_t runIndex,
    CrossSpanEmphasisCache& cache) {
  if (MatchesCachedChain(cache, runs, runIndex)) {
    if (runIndex <= cache.data->lastRunIndex) {
      ResetChainEmittedFlags(*cache.data);
    }
    cache.data->lastRunIndex = runIndex;
    return *cache.data;
  }
  if (!cache.data) {
    cache.data = std::make_unique<EmphasisChainData>();
  }
  EmphasisChainData& chain = *cache.data;
  ResetTouchedChainAggregates(chain);
  const auto [chainStart, chainEnd] = FindJointlyShapedRunRange(runs, spans, runIndex);
  chain.chainStart = chainStart;
  chain.chainEnd = chainEnd;
  chain.exceededLimit = false;
  chain.cachedRunsData = runs.data();
  chain.cachedRunsSize = runs.size();
  chain.lastRunIndex = runIndex;
  chain.clusterData.graphemes.clear();
  chain.clusterData.clusters.clear();
  if (chainEnd == chainStart + 1) {
    chain.combinedText.clear();
    chain.baseOffsets.clear();
    return chain;
  }
  if (!PopulateChainTextAndOffsets(spans, chain) || chain.combinedText.empty()) {
    return chain;
  }
  BuildChainClusterTable(runs, chain);
  for (std::size_t idx = chain.chainStart; idx < chain.chainEnd; ++idx) {
    PopulateChainRunAggregates(runs[idx], chain.baseOffsets[idx - chain.chainStart], chain);
  }
  return chain;
}

void PopulateChainRunAggregates(const TextRun& run, std::size_t baseOffset,
                                EmphasisChainData& chain) {
  const std::size_t textSize = chain.combinedText.size();
  const bool vertical = isVertical(run.writingMode);
  for (const TextGlyph& glyph : run.glyphs) {
    if (!IsEmphasisGlyphVisible(glyph, vertical, run.onPath) || baseOffset >= textSize ||
        glyph.cluster >= textSize - baseOffset) {
      continue;
    }
    const auto idx = FindClusterSpanIndex(static_cast<uint32_t>(glyph.cluster + baseOffset),
                                          chain.clusterData.clusters);
    if (!idx) {
      continue;
    }
    ClusterSpanInfo& cluster = chain.clusterData.clusters[*idx];
    if (cluster.visibleGlyphCount == 0) {
      chain.touchedClusters.push_back(*idx);
    }
    ++cluster.visibleGlyphCount;
    if (cluster.graphemeCount == 1 && !chain.clusterData.graphemes[cluster.firstGrapheme].blocked) {
      GraphemeSpan& grapheme = chain.clusterData.graphemes[cluster.firstGrapheme];
      if (!grapheme.hasCombined) {
        chain.touchedGraphemes.push_back(cluster.firstGrapheme);
      }
      MergeGlyphIntoBounds(grapheme, glyph, vertical, run.onPath);
    }
  }
}

/// Emits the emphasis marks of \p run, whose text is a part of \p spanText.
/// @return Whether \p remainingWork refused a mark.
bool EmitEmphasisRunWithContext(const TextRun& run,
                                const components::ResolvedTextEmphasis& emphasis, float fontSize,
                                const TextEngine& engine, std::size_t& remainingWork,
                                const std::function<void(const Path&)>& emit,
                                const components::ComputedTextComponent::TextSpan* span,
                                std::span<const RcString> fallbackFamilies,
                                const TextEngine::ShapedTextOutlineBudget& outlineBudget,
                                std::string_view spanText, EmphasisClusterData* clusterData,
                                std::size_t clusterBaseOffset) {
  TextEngine::ShapedTextOutlineBudget effectiveBudget = outlineBudget;
  effectiveBudget.remainingWork = &remainingWork;
  const bool vertical = isVertical(run.writingMode);
  const double markSize = static_cast<double>(fontSize) * 0.5;
  const FontVariationSettings* variations =
      !run.fontVariationSettings.empty()                          ? &run.fontVariationSettings
      : (span != nullptr && !span->fontVariationSettings.empty()) ? &span->fontVariationSettings
                                                                  : nullptr;
  const Path mark = BuildEmphasisMarkPath(emphasis.style, vertical, markSize, run.font, engine,
                                          span, fallbackFamilies, variations, effectiveBudget);
  if (mark.empty()) {
    return remainingWork == 0;
  }
  const double scale = engine.scaleForPixelHeight(run.font, fontSize);
  const auto vMetrics = engine.fontVMetrics(run.font);
  const double ascent = static_cast<double>(vMetrics.ascent) * scale;
  const double descent = static_cast<double>(vMetrics.descent) * scale;
  const EmphasisPlacementContext ctx{
      .mark = &mark,
      .markPoints = std::max<std::size_t>(1, mark.points().size()),
      .vertical = vertical,
      .onPath = run.onPath,
      .over = emphasis.position.horizontal == TextEmphasisPosition::Horizontal::Over,
      .right = emphasis.position.vertical == TextEmphasisPosition::Vertical::Right,
      .ascent = ascent,
      .descent = descent,
      .halfEm = (ascent - descent) * 0.5,
      .markSize = markSize,
      .spanText = spanText,
      .clusterData = clusterData,
      .clusterBaseOffset = clusterBaseOffset,
  };
  for (const TextGlyph& glyph : run.glyphs) {
    if (!EmitEmphasisUnitsForGlyph(glyph, ctx, remainingWork, emit)) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool EmitCachedTextEmphasisPaths(std::span<const TextRun> runs,
                                 std::span<const components::ComputedTextComponent::TextSpan> spans,
                                 std::size_t runIndex,
                                 const components::ResolvedTextEmphasis& emphasis, float fontSize,
                                 const TextEngine& engine, std::size_t& remainingWork,
                                 const std::function<void(const Path&)>& emit,
                                 CrossSpanEmphasisCache& cache,
                                 std::span<const RcString> fallbackFamilies,
                                 const TextEngine::ShapedTextOutlineBudget& outlineBudget) {
  if (runIndex >= runs.size() || runIndex >= spans.size() ||
      !CanEmitTextEmphasis(runs[runIndex], emphasis, fontSize)) {
    return false;
  }
  if (remainingWork == 0) {
    return true;
  }
  EmphasisChainData& chain = EnsureEmphasisChainData(runs, spans, runIndex, cache);
  if (chain.chainEnd == chain.chainStart + 1 || chain.exceededLimit) {
    return EmitTextEmphasisPaths(runs[runIndex], emphasis, SafeEmphasisSpanText(spans[runIndex]),
                                 fontSize, engine, remainingWork, emit, &spans[runIndex],
                                 fallbackFamilies, outlineBudget);
  }
  const std::size_t baseOffset = chain.baseOffsets[runIndex - chain.chainStart];
  return EmitEmphasisRunWithContext(runs[runIndex], emphasis, fontSize, engine, remainingWork, emit,
                                    &spans[runIndex], fallbackFamilies, outlineBudget,
                                    chain.combinedText, &chain.clusterData, baseOffset);
}

double MeasureTextEmphasisPadding(const TextEmphasisStyle& style, double fontSizePx,
                                  FontHandle font, const TextEngine& engine,
                                  const components::ComputedTextComponent::TextSpan* span,
                                  std::span<const RcString> fallbackFamilies,
                                  const FontVariationSettings* variations,
                                  const TextEngine::ShapedTextOutlineBudget& outlineBudget,
                                  EmphasisPaddingCache* cache) {
  return MeasureTextEmphasisPaddingImpl(style, fontSizePx, font, engine, span, fallbackFamilies,
                                        variations, outlineBudget, cache);
}

bool EmitTextEmphasisPaths(const TextRun& run, const components::ResolvedTextEmphasis& emphasis,
                           std::string_view spanText, float fontSize, const TextEngine& engine,
                           std::size_t& remainingWork, const std::function<void(const Path&)>& emit,
                           const components::ComputedTextComponent::TextSpan* span,
                           std::span<const RcString> fallbackFamilies,
                           const TextEngine::ShapedTextOutlineBudget& outlineBudget,
                           std::span<const std::size_t> externalClusterBounds,
                           std::size_t clusterBaseOffset) {
  if (!CanEmitTextEmphasis(run, emphasis, fontSize)) {
    return false;
  }
  if (remainingWork == 0) {
    return true;
  }
  TextEngine::ShapedTextOutlineBudget effectiveBudget = outlineBudget;
  effectiveBudget.remainingWork = &remainingWork;
  const bool vertical = isVertical(run.writingMode);
  const double markSize = static_cast<double>(fontSize) * 0.5;
  const FontVariationSettings* variations =
      !run.fontVariationSettings.empty()                          ? &run.fontVariationSettings
      : (span != nullptr && !span->fontVariationSettings.empty()) ? &span->fontVariationSettings
                                                                  : nullptr;
  const Path mark = BuildEmphasisMarkPath(emphasis.style, vertical, markSize, run.font, engine,
                                          span, fallbackFamilies, variations, effectiveBudget);
  if (mark.empty()) {
    return remainingWork == 0;
  }
  const double scale = engine.scaleForPixelHeight(run.font, fontSize);
  const auto vMetrics = engine.fontVMetrics(run.font);
  const double ascent = static_cast<double>(vMetrics.ascent) * scale;
  const double descent = static_cast<double>(vMetrics.descent) * scale;
  EmphasisClusterData clusterData =
      CollectEmphasisClusterData(run, spanText, externalClusterBounds, clusterBaseOffset);
  const EmphasisPlacementContext ctx{
      .mark = &mark,
      .markPoints = std::max<std::size_t>(1, mark.points().size()),
      .vertical = vertical,
      .onPath = run.onPath,
      .over = emphasis.position.horizontal == TextEmphasisPosition::Horizontal::Over,
      .right = emphasis.position.vertical == TextEmphasisPosition::Vertical::Right,
      .ascent = ascent,
      .descent = descent,
      .halfEm = (ascent - descent) * 0.5,
      .markSize = markSize,
      .spanText = spanText,
      .clusterData = &clusterData,
      .clusterBaseOffset = clusterBaseOffset,
  };
  for (const TextGlyph& glyph : run.glyphs) {
    if (!EmitEmphasisUnitsForGlyph(glyph, ctx, remainingWork, emit)) {
      return true;
    }
  }
  return false;
}

}  // namespace donner::svg
