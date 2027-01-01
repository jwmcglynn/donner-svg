#pragma once
/// @file
/// Shared, backend-agnostic text geometry and glyph admission for `RendererInterface::drawText`.
///
/// `RendererTinySkia::drawText` and `RendererGeode::drawText` both place glyphs (outline, stretch,
/// translate, rotate), decorations and bitmap glyphs through this header, so the two renderers
/// compute the same geometry and charge the frame text budget the same way.
///
/// Inputs and outputs are `donner::Path`, `Transform2d`, `TextEngine` and the renderer budgets; no
/// backend paint types appear here. Bitmap glyph admission allocates the decoded glyph pixels.

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/EcsRegistry_fwd.h"
#include "donner/base/Path.h"
#include "donner/base/RelativeLengthMetrics.h"
#include "donner/base/Transform.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/renderer/RendererInterfaceFwd.h"
#include "donner/svg/text/ColrGlyph.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/TextTypes.h"

namespace donner::svg {

class RendererTextMaterializationBudget;
struct TextParams;

/// Immutable layout slice and full-element bounds prepared once for a text effect owner.
struct PreparedTextDraw {
  std::vector<TextRun> runs;
  Box2d elementBounds;
  /// Whether a limit removed the whole text. A removed part is noted in \ref TextRun::refused.
  bool layoutRefused = false;
};

/// Mutable per-call run copy after effect ownership and visibility filtering.
struct TextDrawGeometry {
  std::vector<TextRun> runs;
  Box2d elementBounds;
  /// Whether a limit removed the whole text. A removed part is noted in \ref TextRun::refused.
  bool layoutRefused = false;
};

/// Convert renderer-facing text parameters to the shared layout engine's input.
[[nodiscard]] TextLayoutParams ToTextLayoutParams(const TextParams& params);

/// Resolve one backend draw from a shared element preparation or the direct-caller fallback.
[[nodiscard]] TextDrawGeometry PrepareTextDrawGeometry(
    Registry& registry, const components::ComputedTextComponent& text, const TextParams& params,
    TextEngine& textEngine);

/// Records \p text as lost content of \p renderer if a limit removed spans that could have left a
/// mark. The paint does not matter: the fonts are not known without a layout, and a color glyph
/// needs no fill.
/// @param renderer Renderer that draws the text.
/// @param geometry Layout of the text.
/// @param text Text that is drawn.
/// @param spanEffectOwner Only spans with this `effectOwner` are drawn.
void RecordRefusedText(RendererInterface& renderer, const TextDrawGeometry& geometry,
                       const components::ComputedTextComponent& text, Entity spanEffectOwner);

/// Records a decoration or emphasis mark as lost content of \p renderer if a part of it was
/// refused.
/// @param renderer Renderer that draws the text.
/// @param refused Whether a limit refused a part of the decoration or emphasis mark.
/// @param fillLeavesMark Whether the fill of the decoration or emphasis mark can leave a mark.
/// @param strokeLeavesMark Whether the stroke of the decoration can leave a mark.
void RecordRefusedDecoration(RendererInterface& renderer, bool refused, bool fillLeavesMark,
                             bool strokeLeavesMark);

/**
 * @brief Apply an affine transform to every point of a path.
 *
 * Backend-agnostic replacement for the byte-identical `TransformPath` free
 * functions that previously lived in each renderer TU.
 *
 * @param path The source path.
 * @param transform The transform to apply to each point.
 * @return A new path with all points transformed.
 */
Path TransformPath(const Path& path, const Transform2d& transform);

/**
 * @brief A glyph's outline split into the part that depends only on the glyph
 *   and the part that depends only on where the glyph sits in the run.
 *
 * The two compose back into the placed outline: `TransformPath(outline,
 * glyphFromLocal)` maps to the same place `PlacedGlyphOutline` does. It is not
 * the same arithmetic - that one composes the placement into a single affine -
 * so the two agree as mappings, not bit for bit, whenever a rotation is
 * present.
 *
 * Splitting them lets a renderer key a cache on glyph identity (font, glyph
 * index, effective scale, stretch, rotation) and reuse one outline for every
 * occurrence, carrying the per-occurrence placement as a transform instead of
 * re-deriving and re-transforming the outline for each one.
 */
struct GlyphOutlineAndPlacement {
  /// Raw glyph outline at the glyph's effective scale, with the lengthAdjust
  /// stretch and the per-glyph rotation already baked in. Empty for `.notdef`
  /// and for glyphs with no vector outline.
  Path outline;
  /// Pure translation placing `outline` at its baseline position in the text
  /// element's local space.
  Transform2d glyphFromLocal;
};

/**
 * @brief The affine that places a glyph's unplaced outline at its baseline
 *   position in the text element's local space.
 *
 * A pure translation to `(xPosition, yPosition)`. Per-glyph rotation is NOT
 * here: it is baked into the outline by \ref UnplacedGlyphOutline, so a
 * renderer that rasterises in the outline's own space keeps that space aligned
 * with the pixel grid. Depends only on the glyph's position, so a renderer that
 * caches outlines by glyph identity can compute this per occurrence without
 * touching the font backend.
 *
 * @param glyph The positioned glyph.
 * @return The placement transform.
 */
Transform2d GlyphPlacementTransform(const TextGlyph& glyph);

/**
 * @brief Build a glyph's unplaced outline and its placement transform.
 *
 * Encodes tiny-skia's placement inputs, split at the point where the
 * glyph-identity-dependent work ends:
 *   1. `glyphOutline(font, glyph.glyphIndex, scale * glyph.fontSizeScale,
 *      glyph.allowSyntheticOblique)`,
 *   2. stretch the **raw outline** by `Scale(stretchScaleX, stretchScaleY)`
 *      (only when either differs from 1),
 *   3. rotate by `rotateDegrees` about the glyph's own origin -- these three
 *      produce `outline`,
 *   4. `Translate(xPosition, yPosition)` -- this is `glyphFromLocal`.
 *
 * Steps 1 to 3 depend only on (font, glyph index, `scale * fontSizeScale`,
 * stretch, rotation, synthesis permission); step 4 depends only on the glyph's position.
 *
 * @param textEngine Engine providing glyph outlines.
 * @param font Font handle for the run.
 * @param glyph The positioned glyph (carries position, rotation, stretch).
 * @param scale Per-run pixel-height scale (`scaleForPixelHeight(font, sizePx)`).
 * @return The unplaced outline plus its placement transform.
 */
GlyphOutlineAndPlacement UnplacedGlyphOutline(const TextEngine& textEngine, FontHandle font,
                                              const TextGlyph& glyph, float scale);
GlyphOutlineAndPlacement UnplacedGlyphOutline(const TextEngine& textEngine, FontHandle font,
                                              const TextGlyph& glyph, float scale,
                                              const FontVariationSettings& variations);

/**
 * @brief Build the placed outline for a single glyph in document space.
 *
 * Encodes tiny-skia's exact placement sequence: stretch the raw outline, then
 * position it with `Rotate(rotateDegrees) * Translate(xPosition, yPosition)`
 * composed into ONE affine and applied once. The single composition is
 * load-bearing rather than incidental: the CPU backend's golden images are
 * pinned to that arithmetic, so \ref UnplacedGlyphOutline's two-step form is
 * not a drop-in substitute for it.
 *
 * Returns an empty path for `.notdef` (glyphIndex 0) or when the font has no
 * vector outline for the glyph (e.g. bitmap-only fonts) - callers handle those
 * cases (skip / bitmap path) exactly as before.
 *
 * @param textEngine Engine providing glyph outlines.
 * @param font Font handle for the run.
 * @param glyph The positioned glyph (carries position, rotation, stretch).
 * @param scale Per-run pixel-height scale (`scaleForPixelHeight(font, sizePx)`).
 * @return The placed outline path in the text element's local space.
 */
Path PlacedGlyphOutline(const TextEngine& textEngine, FontHandle font, const TextRun& run,
                        const TextGlyph& glyph, float scale, double warpTolerance);

/// Whether a run has glyphs to draw: a bitmap-only face draws from its bitmap strikes, which need
/// no outline scale, and any other face needs a nonzero one.
/// @param isBitmapFont Whether the run's face has only bitmap glyphs.
/// @param scale `scaleForPixelHeight` of the run's face at its used size.
bool CanRenderTextRun(bool isBitmapFont, float scale);

/**
 * Charges one bitmap glyph to \p budget, at twice the RGBA bytes its metadata reports, and decodes
 * it within those bytes.
 *
 * @param textEngine Engine providing bitmap glyph metadata and pixels.
 * @param font Face that draws the glyph.
 * @param glyphIndex Glyph within \p font.
 * @param scale Pixel scale of \p font including any per-glyph small-cap adjustment.
 * @param budget Frame text budget charged before decode.
 * @param[out] rejected Set when the resource charge fails, after which the caller stops drawing.
 *   A decoder that cannot produce pixels leaves the conservative reservation charged and returns
 *   no bitmap so a scalable face can fall back to its outline.
 * @return The decoded premultiplied bitmap, or `std::nullopt` when the glyph has none, its decoder
 *   is unavailable, or the request was rejected.
 */
std::optional<TextBackend::BitmapGlyph> AdmitBitmapGlyph(TextEngine& textEngine, FontHandle font,
                                                         int glyphIndex, float scale,
                                                         RendererTextMaterializationBudget& budget,
                                                         bool& rejected);

/**
 * Reads the color layers of the glyphs of one text draw and charges the reads to the frame's text
 * budget.
 *
 * A glyph whose paints are refused is read once. Its other occurrences cost nothing.
 */
class ColrGlyphReader {
public:
  /**
   * Returns the color layers of a glyph, or `std::nullopt` if it is not drawn from color layers.
   *
   * @param fontManager Owner of the font.
   * @param font Face that draws the glyph.
   * @param glyphIndex Glyph within \p font.
   * @param budget Budget that each paint and layer record is charged to.
   * @param[out] rejected Whether the budget has ended, after which the caller stops drawing.
   */
  [[nodiscard]] std::optional<std::vector<ColrGlyphLayer>> read(
      const FontManager& fontManager, FontHandle font, int glyphIndex,
      RendererTextMaterializationBudget& budget, bool& rejected);

private:
  std::set<std::pair<Entity, int>> refused_;  ///< Font and glyph index.
};

/// The face that draws one glyph, with its outline scale and whether it has only bitmap glyphs.
struct GlyphFaceScale {
  FontHandle font;          ///< Face that draws the glyph.
  float scale = 0.0f;       ///< `scaleForPixelHeight` of \ref font at the run's used size.
  bool bitmapOnly = false;  ///< True when \ref font has no vector outlines.
};

/**
 * Resolves the face that draws \p glyph. A glyph without a fallback face reuses the run's
 * already computed values; a fallback glyph queries its own face.
 *
 * @param textEngine Engine providing font metrics.
 * @param run Run that contains \p glyph.
 * @param glyph Glyph to resolve.
 * @param runScale `scaleForPixelHeight` of the run's face at its used size.
 * @param runBitmapOnly Whether the run's face has only bitmap glyphs.
 */
GlyphFaceScale ResolveGlyphFace(const TextEngine& textEngine, const TextRun& run,
                                const TextGlyph& glyph, float runScale, bool runBitmapOnly);

/// Warp a glyph-local outline onto the perpendicular vectors of a stretched text path.
Path WarpGlyphOutline(const Path& outline, const StretchedTextPath& mapping, const TextGlyph& glyph,
                      double tolerance = Path::kLocalFlattenTolerance);

/// Derive a path-local warp tolerance from a local-to-device transform.
double TextWarpToleranceFor(const Transform2d& deviceFromLocal);

/**
 * @brief Compute the text element's bounding box for `objectBoundingBox` paint.
 *
 * This is the union of the cells of the painted glyphs, in every writing mode. The cells are the
 * ones that `getBBox()` uses (\ref PlacedGlyphCellBounds): as long as the advance of the glyph, and
 * across the line as large as the ascent and descent of the font, not its ink. A `tspan` has no
 * bounding box of its own, so gradient and pattern paint on a span also maps through this box.
 *
 * Glyphs without an area add nothing. Unlike in `getBBox()`, missing glyphs (`.notdef`) add nothing
 * either, because the renderers do not draw them. Without any other glyph, the result is an empty
 * (default) `Box2d`.
 *
 * @param textEngine Engine providing per-run scale + font v-metrics.
 * @param runs Positioned layout runs.
 * @return The text bounding box in the element's local space.
 */
Box2d ComputeTextBounds(const TextEngine& textEngine, const std::vector<TextRun>& runs);

/**
 * @brief Drop the glyphs of runs this draw is not responsible for painting.
 *
 * Two reasons take a run out of a draw:
 *
 * 1. `visibility: hidden` and `visibility: collapse` suppress painting only, so such a span is
 *    still laid out, still advances the pen for the spans that follow it, and still contributes to
 *    the element's object bounding box.
 * 2. A span whose `clip-path`, `mask`, or `filter` gives it its own rendering instance is painted
 *    by that instance, inside that effect's layer, and not by the text root's draw. `effectOwner`
 *    names the instance responsible, and \p spanEffectOwner is the one doing the drawing.
 *
 * Backends call this on their local copy of the layout runs after \ref ComputeTextBounds, so the
 * element-level bounding box that `objectBoundingBox` paint maps through stays the same for every
 * draw of the element.
 *
 * Runs are index-aligned with \p text.spans; a run past the end of the span list is left alone.
 *
 * @param text The computed text component supplying per-span visibility and ownership.
 * @param spanEffectOwner The span entity this draw paints, or `entt::null` for the text root's own
 *   draw.
 * @param runs Layout runs to filter in place.
 */
void ClearUnpaintedSpanGlyphs(const components::ComputedTextComponent& text,
                              entt::entity spanEffectOwner, std::vector<TextRun>& runs);

/// Lines that CSS Text Decoration 3 paints beneath a run's glyphs; line-through paints above them.
inline constexpr TextDecoration kDecorationLinesBeneathText =
    TextDecoration::Underline | TextDecoration::Overline;

/// Call `draw` for each origin that has a line in `emittedLines`, so a paint pass skips origins
/// it would draw nothing for before resolving their paint.
template <typename DrawFn>
void ForEachEmittingOrigin(std::span<const components::TextDecorationOrigin> origins,
                           TextDecoration emittedLines, const DrawFn& draw) {
  for (const auto& origin : origins) {
    if ((origin.lines & emittedLines) != TextDecoration::None) {
      draw(origin);
    }
  }
}

/// Run `fill` and `stroke` in the order `paintOrder` gives them; SVG 2 section 11.11 orders a
/// decoration's own fill and stroke by the `paint-order` where it is declared.
template <typename FillFn, typename StrokeFn>
void PaintFillAndStroke(const PaintOrder& paintOrder, const FillFn& fill, const StrokeFn& stroke) {
  if (paintOrder.strokeBeforeFill()) {
    stroke();
    fill();
  } else {
    fill();
    stroke();
  }
}

/**
 * Paint a run's intrinsic glyph resources and ordinary outline fills in glyph order.
 *
 * `outlineGlyphIndices` maps each outline occurrence to its glyph in the run. Before each outline,
 * `drawResources` receives the half-open gap of glyphs that have no ordinary outline because an
 * intrinsic resource replaces it. A final call receives the trailing gap. This keeps immediate
 * bitmap draws ordered around deferred resident outlines on Geode and uses the same segmentation
 * on TinySkia.
 *
 * @param glyphCount Number of glyphs in the run.
 * @param outlineGlyphIndices Strictly increasing glyph indices for ordinary outline occurrences.
 * @param drawResources Draws intrinsic resources in `[first, end)`; false aborts the pass.
 * @param drawOutline Draws the outline occurrence at the supplied ordinal.
 * @return False when `drawResources` rejects a gap; otherwise true.
 */
template <typename DrawResources, typename DrawOutline>
bool PaintTextGlyphFillInOrder(std::size_t glyphCount,
                               std::span<const std::size_t> outlineGlyphIndices,
                               DrawResources&& drawResources, DrawOutline&& drawOutline) {
  std::size_t first = 0;
  for (std::size_t outline = 0; outline < outlineGlyphIndices.size(); ++outline) {
    const std::size_t glyph = outlineGlyphIndices[outline];
    if (!drawResources(first, glyph)) {
      return false;
    }
    first = glyph + 1u;
    drawOutline(outline);
  }
  return drawResources(first, glyphCount);
}

/// Emit bounded decoration paths while preserving each originating declaration.
/// @param run Laid-out glyph run.
/// @param origin Declaration whose geometry is emitted.
/// @param emittedLines Subset of the origin's lines to emit, so callers can paint lines beneath
///   and above the glyphs in separate passes. Positions still account for all of the origin's
///   lines.
/// @param originCount Number of declarations affecting the span.
/// @param fontSize Used run size for direct-caller fallback metrics.
/// @param engine Font metrics provider.
/// @param deviceFromLocal Transform used to resolve each segment's thickness direction.
/// @param remainingWork Shared per-draw geometry work allowance.
/// @param emit Paint callback for each generated path.
/// @return Whether the allowance refused a part of the decoration.
bool EmitTextDecorationPaths(const TextRun& run, const components::TextDecorationOrigin& origin,
                             TextDecoration emittedLines, std::size_t originCount, float fontSize,
                             const TextEngine& engine, const Transform2d& deviceFromLocal,
                             std::size_t& remainingWork,
                             const std::function<void(const Path&)>& emit);

/// Return the first extended grapheme cluster of \p text when it fits within the emphasis-mark
/// byte and codepoint bounds, or an empty view otherwise.
std::string_view FirstEmphasisGraphemeSlice(std::string_view text);

/// Build a \ref TextEngine::ShapedTextOutlineBudget wired to \p budget.
/// @param budget Frame text materialization budget enforcing pre-decode and post-decode limits.
TextEngine::ShapedTextOutlineBudget MakeTextOutlineBudget(
    RendererTextMaterializationBudget& budget);

/// Resolves the UTF-8 source slice and external cluster boundaries for `text-emphasis` on run
/// \p runIndex, extending across subsequent runs shaped jointly with it so ligatures and conjuncts
/// spanning `<tspan>` boundaries derive emphasis marks from the complete source graphemes.
/// @param runs All laid-out runs of the text element.
/// @param spans Corresponding computed spans.
/// @param runIndex Index of the run currently being emphasized.
/// @param storage Backing buffer populated only when extending across runs.
/// @param externalClusterBounds Receives byte offsets of glyphs owned by other runs in the chain.
/// @param clusterBaseOffset Optional byte offset of \p runIndex within the returned combined slice.
/// @return UTF-8 slice indexed by `clusterBaseOffset + runs[runIndex].glyphs[i].cluster`.
std::string_view ResolveCrossSpanEmphasisText(
    std::span<const TextRun> runs,
    std::span<const components::ComputedTextComponent::TextSpan> spans, std::size_t runIndex,
    std::string& storage, std::vector<std::size_t>& externalClusterBounds,
    std::size_t* clusterBaseOffset = nullptr);

struct EmphasisChainData;

/// Per-draw cache reusing cross-span emphasis chain discovery, source concatenation, and
/// grapheme segmentation across consecutive runs shaped jointly.
struct CrossSpanEmphasisCache {
  CrossSpanEmphasisCache();
  ~CrossSpanEmphasisCache();
  CrossSpanEmphasisCache(const CrossSpanEmphasisCache&) = delete;
  CrossSpanEmphasisCache& operator=(const CrossSpanEmphasisCache&) = delete;
  CrossSpanEmphasisCache(CrossSpanEmphasisCache&&) noexcept;
  CrossSpanEmphasisCache& operator=(CrossSpanEmphasisCache&&) noexcept;

  std::unique_ptr<EmphasisChainData> data;
};

/// Emit bounded CSS `text-emphasis` mark paths for one laid-out text run, reusing chain
/// discovery, source concatenation, and grapheme segmentation across consecutive jointly-shaped
/// runs via \p cache.
/// @param runs All laid-out runs of the text element.
/// @param spans Corresponding computed spans.
/// @param runIndex Index of the run currently being emphasized.
/// @param emphasis Resolved emphasis mark style, color, and side.
/// @param fontSize Used run font size in local pixels.
/// @param engine Font metrics and glyph outline provider (used for string marks).
/// @param remainingWork Shared per-draw geometry work allowance.
/// @param emit Paint callback for each generated mark path.
/// @param cache Per-draw cache reused across runs in one `drawText` call.
/// @param fallbackFamilies Element-level fallback families when the owning span has none.
/// @param outlineBudget Optional admission callbacks for custom string-mark shaping and decoding.
/// @return Whether the allowance refused a mark.
bool EmitCachedTextEmphasisPaths(std::span<const TextRun> runs,
                                 std::span<const components::ComputedTextComponent::TextSpan> spans,
                                 std::size_t runIndex,
                                 const components::ResolvedTextEmphasis& emphasis, float fontSize,
                                 const TextEngine& engine, std::size_t& remainingWork,
                                 const std::function<void(const Path&)>& emit,
                                 CrossSpanEmphasisCache& cache,
                                 std::span<const RcString> fallbackFamilies = {},
                                 const TextEngine::ShapedTextOutlineBudget& outlineBudget = {});

/// Per-draw or per-element cache and shared work allowance for \ref MeasureTextEmphasisPadding.
struct EmphasisPaddingCache {
  static constexpr std::size_t kMaximumEntries = 64;
  std::size_t remainingWork = Path::kMaximumGeometryQueryWork;
  struct Entry {
    RcString text;
    FontHandle font;
    double fontSizePx = 0.0;
    int weight = 400;
    int style = 0;
    int stretch = 5;
    bool allowSyntheticOblique = true;
    FontVariant fontVariant = FontVariant::Normal;
    FontSynthesisSmallCaps fontSynthesisSmallCaps = FontSynthesisSmallCaps::Auto;
    FontVariationSettings variations;
    std::vector<RcString> families;
    double padding = 0.0;
  };
  std::vector<Entry> entries;
};

/// Returns conservative symmetric padding covering the shaped emphasis mark outline for \p style
/// and \p fontSizePx, falling back to `1.4 * fontSizePx` for built-in marks or unavailable marks.
[[nodiscard]] double MeasureTextEmphasisPadding(
    const TextEmphasisStyle& style, double fontSizePx, FontHandle font, const TextEngine& engine,
    const components::ComputedTextComponent::TextSpan* span = nullptr,
    std::span<const RcString> fallbackFamilies = {},
    const FontVariationSettings* variations = nullptr,
    const TextEngine::ShapedTextOutlineBudget& outlineBudget = {},
    EmphasisPaddingCache* cache = nullptr);

/// Emit bounded CSS `text-emphasis` mark paths for one laid-out text run.
/// @param run Laid-out glyph run.
/// @param emphasis Resolved emphasis mark style, color, and side.
/// @param spanText UTF-8 slice for this span, indexed by `clusterBaseOffset + glyph.cluster`.
/// @param fontSize Used run font size in local pixels.
/// @param engine Font metrics and glyph outline provider (used for string marks).
/// @param remainingWork Shared per-draw geometry work allowance.
/// @param emit Paint callback for each generated mark path.
/// @param span Optional owning span providing font-family fallback metadata for custom marks.
/// @param fallbackFamilies Element-level fallback families when \p span has none.
/// @param outlineBudget Optional admission callbacks for custom string-mark shaping and decoding.
/// @param externalClusterBounds Byte offsets of glyphs in other jointly-shaped runs.
/// @param clusterBaseOffset Byte offset of \p run within \p spanText when extended across runs.
/// @return Whether the allowance refused a mark.
bool EmitTextEmphasisPaths(const TextRun& run, const components::ResolvedTextEmphasis& emphasis,
                           std::string_view spanText, float fontSize, const TextEngine& engine,
                           std::size_t& remainingWork, const std::function<void(const Path&)>& emit,
                           const components::ComputedTextComponent::TextSpan* span = nullptr,
                           std::span<const RcString> fallbackFamilies = {},
                           const TextEngine::ShapedTextOutlineBudget& outlineBudget = {},
                           std::span<const std::size_t> externalClusterBounds = {},
                           std::size_t clusterBaseOffset = 0);

}  // namespace donner::svg
