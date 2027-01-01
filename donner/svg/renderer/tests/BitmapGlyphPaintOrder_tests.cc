#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/css/FontFace.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/TextTier.h"
#include "donner/svg/text/tests/SfntTableTestUtils.h"

namespace donner::svg {
namespace {

constexpr std::string_view kSbixFont =
    "third_party/resvg-test-suite/fonts/case-scoped/text/color-font/sbix/"
    "CFF-and-SBIX.otf";

std::vector<std::uint8_t> LoadFont() {
  std::ifstream input(Runfiles::instance().Rlocation(std::string(kSbixFont)), std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

using tests::SvgGlyphTable;
using tests::WithSfntTable;

std::vector<std::uint8_t> HideSfntTable(std::vector<std::uint8_t> bytes, std::string_view tag) {
  if (bytes.size() < 12u || tag.size() != 4u) {
    ADD_FAILURE() << "Invalid font or table tag";
    return {};
  }
  const std::size_t count = (static_cast<std::size_t>(bytes[4]) << 8u) | bytes[5];
  if (count > (bytes.size() - 12u) / 16u) {
    ADD_FAILURE() << "Invalid SFNT table directory";
    return {};
  }
  for (std::size_t index = 0; index < count; ++index) {
    const std::size_t record = 12u + index * 16u;
    if (std::equal(tag.begin(), tag.end(), bytes.begin() + record)) {
      bytes[record + 3u] = bytes[record + 3u] == 'x' ? 'w' : 'x';
      return bytes;
    }
  }
  ADD_FAILURE() << "Font does not contain table " << tag;
  return {};
}

bool CorruptHighestResolutionPngPayload(std::vector<std::uint8_t>& bytes) {
  constexpr std::array<std::uint8_t, 4> kIdat = {'I', 'D', 'A', 'T'};
  const auto idat = std::find_end(bytes.begin(), bytes.end(), kIdat.begin(), kIdat.end());
  if (idat == bytes.end() || bytes.end() - idat <= static_cast<std::ptrdiff_t>(kIdat.size())) {
    return false;
  }
  *(idat + static_cast<std::ptrdiff_t>(kIdat.size())) ^= 0xffu;
  return true;
}

void AddFontFace(FontManager& manager, std::vector<std::uint8_t> bytes, bool trusted = true) {
  css::FontFaceSource fontSource;
  fontSource.kind = css::FontFaceSource::Kind::Data;
  fontSource.payload = std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes));
  fontSource.trusted = trusted;
  css::FontFace face;
  face.familyName = RcString("Bitmap");
  face.sources.push_back(std::move(fontSource));
  manager.addFontFace(face);
}

struct GlyphProbe {
  int glyphIndex = 0;
  double xPosition = 0.0;
  double xAdvance = 0.0;

  bool operator==(const GlyphProbe&) const = default;

  friend void PrintTo(const GlyphProbe& glyph, std::ostream* stream) {
    *stream << "{glyph=" << glyph.glyphIndex << ", x=" << glyph.xPosition
            << ", advance=" << glyph.xAdvance << "}";
  }
};

std::vector<Box2d> PathBounds(const std::vector<Path>& paths) {
  std::vector<Box2d> result;
  result.reserve(paths.size());
  for (const Path& path : paths) {
    result.push_back(path.bounds());
  }
  return result;
}

std::vector<Box2d> OutlineBounds(const std::vector<TextGlyphOutline>& outlines) {
  std::vector<Box2d> result;
  result.reserve(outlines.size());
  for (const TextGlyphOutline& outline : outlines) {
    result.push_back(outline.path.bounds());
  }
  return result;
}

struct SceneRender {
  RendererBitmap bitmap;
  RendererResourceStats stats;
  std::vector<std::vector<GlyphProbe>> runs;
  Box2d preAdmissionInkBounds;
  std::optional<Box2d> preAdmissionExtent;
  std::vector<Box2d> preAdmissionPathConversionBounds;
  std::vector<Box2d> preAdmissionOutlineConversionBounds;
  std::optional<Box2d> finalExtent;
  std::vector<Box2d> finalPathConversionBounds;
  std::vector<Box2d> finalOutlineConversionBounds;
  std::vector<Box2d> preAdmissionGlyphPathBounds;
  Box2d inkBounds;
  std::vector<std::optional<Box2d>> characterInk;  ///< Extents of the characters.
  std::vector<Box2d> glyphPathBounds;
  std::size_t convertedOutlines = 0;      ///< Number of outlines that the text converts to.
  std::size_t convertedPartOutlines = 0;  ///< The same for the element with the ID "part".
  bool bitmapMetricsAvailable = false;
  bool bitmapDecoded = false;
  bool scalableOutlineAvailable = false;
};

/// The cell of the first character of \p text, or \c std::nullopt if \p text is empty, as in the
/// blank reference scenes.
std::optional<Box2d> FirstCharacterExtent(const SVGTextElement& text) {
  const Expected<Box2d, DomError> extent = text.getExtentOfChar(0);
  return extent.has_value() ? std::optional<Box2d>(*extent) : std::nullopt;
}

/// An SFNT table to add to the font: the tag and the content.
using ExtraTable = std::pair<std::string_view, std::vector<std::uint8_t>>;

SceneRender RenderScene(std::string_view body, bool includeSbix = true,
                        std::string_view selector = {}, bool corruptSbixPng = false,
                        std::string_view svgGlyph = {}, bool trustedFont = true,
                        bool captureConversions = false,
                        const std::vector<ExtraTable>& extraTables = {},
                        std::optional<std::size_t> maximumDecodeWork = std::nullopt) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  const std::string source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="96" height="96")svg"
      R"svg( font-size="62.5" font-family="Bitmap">)svg" +
      std::string(body) + "</svg>";
  auto parsed = parser::SVGParser::ParseSVG(source, warnings);
  if (parsed.hasError()) {
    ADD_FAILURE() << "Could not parse sbix paint-order scene: " << parsed.error().reason;
    return {};
  }
  SVGDocument document = std::move(parsed.result());
  Registry& registry = document.registry();
  auto& manager = registry.ctx().contains<FontManager>()
                      ? registry.ctx().get<FontManager>()
                      : registry.ctx().emplace<FontManager>(registry);
  std::vector<std::uint8_t> bytes = LoadFont();
  if (!includeSbix) {
    bytes = HideSfntTable(std::move(bytes), "sbix");
  } else if (corruptSbixPng && !CorruptHighestResolutionPngPayload(bytes)) {
    ADD_FAILURE() << "Could not locate the sbix PNG payload";
    return {};
  }
  if (!svgGlyph.empty()) {
    bytes = WithSfntTable(bytes, "SVG ", SvgGlyphTable(/*glyphIndex=*/2u, svgGlyph));
  }
  for (const auto& [tag, content] : extraTables) {
    bytes = WithSfntTable(bytes, tag, content);
  }
  AddFontFace(manager, std::move(bytes), trustedFont);

  SceneRender result;
  std::optional<SVGElement> selected;
  if (!selector.empty()) {
    selected = document.querySelector(selector);
    EXPECT_THAT(selected, testing::Optional(testing::_)) << selector;
    if (!selected) {
      return result;
    }
    const SVGTextElement text = selected->cast<SVGTextElement>();
    result.preAdmissionInkBounds = text.inkBoundingBox();
    result.preAdmissionExtent = FirstCharacterExtent(text);
    if (captureConversions) {
      result.preAdmissionPathConversionBounds = PathBounds(text.convertToPath());
      result.preAdmissionOutlineConversionBounds = OutlineBounds(text.convertToOutlineGlyphs());
    }
    TextEngine& engine = registry.ctx().get<TextEngine>();
    for (const Path& path : engine.computedGlyphPaths(selected->entityHandle())) {
      result.preAdmissionGlyphPathBounds.push_back(path.bounds());
    }
  }

  std::unique_ptr<RendererInterface> renderer = CreateActiveRendererInstance();
  if (!renderer) {
    ADD_FAILURE() << "Active renderer is unavailable";
    return {};
  }
  if (maximumDecodeWork) {
    LimitGlyphDecodeWork(*renderer, *maximumDecodeWork);
  }
  RendererDriver(*renderer).draw(document);
  result.stats = renderer->resourceStats();
  result.bitmap = SnapshotActiveFrame(*renderer);
  if (selector.empty()) {
    return result;
  }
  result.finalExtent = FirstCharacterExtent(selected->cast<SVGTextElement>());
  if (captureConversions) {
    result.finalPathConversionBounds = PathBounds(selected->cast<SVGTextElement>().convertToPath());
    result.finalOutlineConversionBounds =
        OutlineBounds(selected->cast<SVGTextElement>().convertToOutlineGlyphs());
  }
  auto access = document.writeAccess();
  TextEngine& engine = registry.ctx().get<TextEngine>();
  const auto& geometry = engine.ensureComputedTextGeometryComponent(selected->entityHandle());
  result.inkBounds = engine.computedInkBounds(selected->entityHandle());
  for (const auto& character : geometry.characters) {
    result.characterInk.push_back(character.hasExtent ? std::optional(character.extent)
                                                      : std::nullopt);
  }
  for (const Path& path : engine.computedGlyphPaths(selected->entityHandle())) {
    result.glyphPathBounds.push_back(path.bounds());
  }
  result.convertedOutlines = engine.computedGlyphOutlines(selected->entityHandle()).size();
  if (const std::optional<SVGElement> part = document.querySelector("#part")) {
    result.convertedPartOutlines = engine.computedGlyphOutlines(part->entityHandle()).size();
  }
  for (const TextRun& run : geometry.runs) {
    if (run.glyphs.empty()) {
      continue;
    }
    std::vector<GlyphProbe>& glyphs = result.runs.emplace_back();
    for (const TextGlyph& glyph : run.glyphs) {
      glyphs.push_back({glyph.glyphIndex, glyph.xPosition, glyph.xAdvance});
    }
    if (!result.bitmapMetricsAvailable && !result.bitmapDecoded &&
        !result.scalableOutlineAvailable) {
      const TextGlyph& glyph = run.glyphs.front();
      const FontHandle font = GlyphFont(run, glyph);
      const float scale =
          engine.scaleForPixelHeight(font, run.usedFontSizePx) * glyph.fontSizeScale;
      const auto metrics = engine.bitmapGlyphMetrics(font, glyph.glyphIndex, scale);
      result.bitmapMetricsAvailable = metrics.has_value();
      result.bitmapDecoded = metrics && engine.bitmapGlyphDecodeResult(*metrics) ==
                                            TextEngine::BitmapGlyphDecodeResult::Decoded;
      result.scalableOutlineAvailable = !engine.glyphOutline(font, glyph.glyphIndex, scale).empty();
    }
  }
  return result;
}

void ExpectOutlineFallbackMatches(const SceneRender& actual, const SceneRender& reference,
                                  std::string_view label) {
  SCOPED_TRACE(label);
  ASSERT_THAT(reference.preAdmissionPathConversionBounds, testing::SizeIs(1u));
  ASSERT_THAT(reference.preAdmissionOutlineConversionBounds, testing::SizeIs(1u));
  ASSERT_THAT(reference.finalPathConversionBounds, testing::SizeIs(1u));
  ASSERT_THAT(reference.finalOutlineConversionBounds, testing::SizeIs(1u));
  EXPECT_THAT(actual.runs, testing::Eq(reference.runs));
  EXPECT_THAT(actual.preAdmissionInkBounds, testing::Eq(reference.preAdmissionInkBounds));
  EXPECT_THAT(actual.preAdmissionExtent, testing::Eq(reference.preAdmissionExtent));
  EXPECT_THAT(actual.preAdmissionPathConversionBounds,
              testing::Eq(reference.preAdmissionPathConversionBounds));
  EXPECT_THAT(actual.preAdmissionOutlineConversionBounds,
              testing::Eq(reference.preAdmissionOutlineConversionBounds));
  EXPECT_THAT(actual.inkBounds, testing::Eq(reference.inkBounds));
  EXPECT_THAT(actual.finalExtent, testing::Eq(reference.finalExtent));
  EXPECT_THAT(actual.preAdmissionInkBounds, testing::Eq(actual.inkBounds));
  EXPECT_THAT(actual.preAdmissionExtent, testing::Eq(actual.finalExtent));
  EXPECT_THAT(actual.finalPathConversionBounds, testing::Eq(reference.finalPathConversionBounds));
  EXPECT_THAT(actual.finalOutlineConversionBounds,
              testing::Eq(reference.finalOutlineConversionBounds));
  EXPECT_THAT(actual.preAdmissionPathConversionBounds,
              testing::Eq(actual.finalPathConversionBounds));
  EXPECT_THAT(actual.preAdmissionOutlineConversionBounds,
              testing::Eq(actual.finalOutlineConversionBounds));
  EXPECT_THAT(actual.glyphPathBounds, testing::Eq(reference.glyphPathBounds));
  editor::tests::CompareBitmapToBitmap(actual.bitmap, reference.bitmap, std::string(label),
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ScalableSbixGeometryIsStableAcrossFirstDraw) {
  const SceneRender actual =
      RenderScene(R"(<text id="probe" x="16" y="80">A</text>)", true, "#probe");
  ASSERT_THAT(actual.bitmapDecoded, testing::IsTrue());
  ASSERT_THAT(actual.scalableOutlineAvailable, testing::IsTrue());
  // The 512 strike covers one em, scaled to 62.5 user units with its bottom at y=80.
  EXPECT_THAT(actual.inkBounds, testing::Eq(Box2d::FromXYWH(16, 17.5, 62.5, 62.5)));
  EXPECT_THAT(actual.preAdmissionInkBounds, testing::Eq(actual.inkBounds));
  EXPECT_THAT(actual.preAdmissionExtent, testing::Eq(actual.finalExtent));
  EXPECT_THAT(actual.preAdmissionGlyphPathBounds, testing::IsEmpty());
  EXPECT_THAT(actual.glyphPathBounds, testing::IsEmpty());
}

TEST(BitmapGlyphPaintOrderTest, ColrLayerIsDrawnInItsPaletteColor) {
  // One palette with two colors, each as blue, green, red and alpha: green, then red.
  const std::vector<std::uint8_t> cpal = {0,  0, 0, 2, 0,    1, 0,    2, 0, 0,    0,
                                          14, 0, 0, 0, 0xff, 0, 0xff, 0, 0, 0xff, 0xff};
  // Version 0: glyph 2, which is "A", has one layer. It is the outline of glyph 2 in color 1.
  const std::vector<std::uint8_t> colr = {0, 0, 0, 1, 0, 0, 0, 14, 0, 0, 0, 20,
                                          0, 1, 0, 2, 0, 0, 0, 1,  0, 2, 0, 1};
  const SceneRender colored =
      RenderScene(R"(<text x="16" y="80">A</text>)", /*includeSbix=*/false, /*selector=*/{},
                  /*corruptSbixPng=*/false, /*svgGlyph=*/{}, /*trustedFont=*/true,
                  /*captureConversions=*/false, {{"CPAL", cpal}, {"COLR", colr}});
  const SceneRender reference =
      RenderScene(R"(<text x="16" y="80" fill="red">A</text>)", /*includeSbix=*/false);
  editor::tests::CompareBitmapToBitmap(colored.bitmap, reference.bitmap, "colr_layer_color",
                                       editor::tests::PixelmatchIdentityParams());
}

/// Draw a scene with a version 1 color glyph for "A": its own outline in red, with a clip box. The
/// box is 320 font units high, and one user unit of the scene is 16 font units.
/// @param body Content of the SVG document.
/// @param right256 High byte of the right side of the box. The low byte is 0x40.
/// @param left256 High byte of the left side of the box. The low byte is zero.
/// @param nested Whether the box belongs to another color glyph, which is all that "A" draws.
SceneRender RenderClippedColorGlyph(std::string_view body, std::uint8_t right256,
                                    std::uint8_t left256 = 0, bool nested = false) {
  const std::vector<std::uint8_t> cpal = {0, 0, 0,  1, 0, 1, 0, 1,    0,
                                          0, 0, 14, 0, 0, 0, 0, 0xff, 0xff};
  std::vector<std::uint8_t> colr = {
      0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,                      // Version 1, no records of
                                                                     // version 0.
      0, 0, 0, 34, 0, 0, 0, 0, 0, 0, 0, 55, 0, 0, 0, 0, 0, 0, 0, 0,  // Offsets of the lists.
      0, 0, 0, 1, 0, 2, 0, 0, 0, 10,                  // Base glyph list: glyph 2 is painted
                                                      // by the next.
      10, 0, 0, 6, 0, 2,                              // PaintGlyph: outline of glyph 2.
      2, 0, 0, 0x40, 0,                               // PaintSolid: color 0.
      1, 0, 0, 0, 1, 0, 2, 0, 2, 0, 0, 12,            // Clip list: one box for
                                                      // glyph 2.
      1, left256, 0, 0, 0, right256, 0x40, 1, 0x40};  // Box: left, bottom, right and top side.
  if (nested) {
    // Glyph 1 gets the paint and the box, and glyph 2 is a PaintColrGlyph of glyph 1.
    colr = {0,  1,       0, 0,    0, 0,        0,    0, 0,   0,  0, 0,  0, 0,                     //
            0,  0,       0, 34,   0, 0,        0,    0, 0,   0,  0, 64, 0, 0, 0, 0,  0, 0, 0, 0,  //
            0,  0,       0, 2,    0, 1,        0,    0, 0,   16, 0, 2,  0, 0, 0, 27,              //
            10, 0,       0, 6,    0, 2,                                                           //
            2,  0,       0, 0x40, 0,                                                              //
            11, 0,       1,                                                                       //
            1,  0,       0, 0,    1, 0,        1,    0, 1,   0,  0, 12,                           //
            1,  left256, 0, 0,    0, right256, 0x40, 1, 0x40};
  }
  return RenderScene(body, /*includeSbix=*/false, "#probe", /*corruptSbixPng=*/false,
                     /*svgGlyph=*/{}, /*trustedFont=*/true, /*captureConversions=*/false,
                     {{"CPAL", cpal}, {"COLR", colr}});
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphIsClippedToItsClipBox) {
  const SceneRender clipped =
      RenderClippedColorGlyph(R"(<text id="probe" x="16" y="80">A</text>)", /*right256=*/1);
  // The box is 0x140 = 320 units wide and high, so it is a square of 20 user units above (16, 80).
  // An edge that starts at the box is rounded a little differently than one that starts outside, so
  // the pixels along the slanted edges can differ slightly.
  const SceneRender reference = RenderScene(
      R"svg(<clipPath id="box"><rect x="16" y="60" width="20" height="20"/></clipPath>
         <g clip-path="url(#box)"><text x="16" y="80" fill="red">A</text></g>)svg",
      /*includeSbix=*/false);
  editor::tests::CompareBitmapToBitmap(
      clipped.bitmap, reference.bitmap, "colr_clip_box",
      {.threshold = 0.02f, .maxMismatchedPixels = 25, .includeAntiAliasing = true});
  EXPECT_THAT(clipped.inkBounds.topLeft.y, testing::DoubleNear(60.0, 1e-3));
  EXPECT_THAT(clipped.inkBounds.bottomRight.x, testing::DoubleNear(36.0, 1e-3));
}

TEST(BitmapGlyphPaintOrderTest, NestedColorGlyphIsClippedToItsOwnClipBox) {
  constexpr std::string_view kText = R"(<text id="probe" x="16" y="80">A</text>)";
  const SceneRender direct = RenderClippedColorGlyph(kText, /*right256=*/1);
  const SceneRender nested =
      RenderClippedColorGlyph(kText, /*right256=*/1, /*left256=*/0, /*nested=*/true);
  editor::tests::CompareBitmapToBitmap(nested.bitmap, direct.bitmap, "colr_nested_clip_box",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ClippedLayerIsChargedToTheTextBudget) {
  // Clipping can make a path larger than its outline in the font, so the charge for reading the
  // outline does not cover it.
  constexpr std::string_view kText = R"(<text id="probe" x="16" y="80">A</text>)";
  const SceneRender clipped = RenderClippedColorGlyph(kText, /*right256=*/1);
  const SceneRender hidden = RenderClippedColorGlyph(kText, /*right256=*/0x41, /*left256=*/0x40);
  EXPECT_THAT(clipped.stats.textMaterializationPoints,
              testing::Gt(hidden.stats.textMaterializationPoints));
}

/// Clip box in font units: left, bottom, right and top side.
using TestClipBox = std::array<std::int16_t, 4>;

/// Further properties of the font of \ref RenderLayeredColorGlyphs.
struct LayeredFontOptions {
  /// Number of further layers with an outline that is empty, so there is hardly any work to measure
  /// them. Each has 16 paints, because there are 14 transforms around it.
  std::uint8_t emptyLayers = 0;
  bool refuseA = false;   ///< Whether "A" is refused after all its layers were read.
  bool refusedB = false;  ///< Whether "B" has a color record that is refused, and the clip box.
  bool colorB = false;    ///< Whether "B" is a color glyph with the same layers as "A".
  std::string_view part;  ///< Text of a `<tspan>` with the ID "part" at the end.
  /// Number of font units by which a PaintTranslate moves each layer that is not empty to the
  /// right.
  std::int16_t layerShift = 0;
};

/// Draw \p text, where "A" is a version 1 color glyph with \p layers equal layers, and a clip box
/// if there is a \p box. All glyphs are at (16, 80), except the last one, which is 40 user units
/// further right.
SceneRender RenderLayeredColorGlyphs(const std::string& text, std::uint8_t layers,
                                     const std::optional<TestClipBox>& box,
                                     std::optional<std::size_t> maximumDecodeWork = std::nullopt,
                                     const LayeredFontOptions& options = {}) {
  const std::vector<std::uint8_t> cpal = {0, 0, 0,  1, 0, 1, 0, 1,    0,
                                          0, 0, 14, 0, 0, 0, 0, 0xff, 0xff};
  const std::uint8_t records = options.refusedB || options.colorB ? 2 : 1;
  const auto entries =
      static_cast<std::uint8_t>(layers + options.emptyLayers + (options.refuseA ? 1 : 0));
  const std::size_t layerList = 38u + records * 6u;
  // Behind the layer list: PaintColrLayers, PaintGlyph and PaintSolid. Then each PaintTranslate,
  // PaintGlyph and PaintSolid of the empty layers, PaintColrGlyph for "B", and PaintTranslate,
  // PaintGlyph and PaintSolid of a moved layer.
  const std::size_t paints = layerList + 4u + entries * 4u;
  constexpr std::size_t kTransforms = 14;
  const std::size_t emptyLayer = paints + 17u;
  const std::size_t paintOfB = emptyLayer + (options.emptyLayers > 0 ? kTransforms * 8u + 11u : 0u);
  const std::size_t movedLayer = paintOfB + (options.refusedB ? 3u : 0u);
  const std::size_t clipList = movedLayer + (options.layerShift != 0 ? 19u : 0u);
  const std::size_t layer = options.layerShift != 0 ? movedLayer : paints + 6u;
  std::vector<std::uint8_t> colr = {0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  tests::AppendBe32(colr, 34);  // Base glyph list.
  tests::AppendBe32(colr, static_cast<std::uint32_t>(layerList));
  tests::AppendBe32(colr, box ? static_cast<std::uint32_t>(clipList) : 0u);
  tests::AppendBe32(colr, 0);
  tests::AppendBe32(colr, 0);
  colr.insert(colr.end(), {0, 0, 0, records, 0, 2});  // Glyph 2 is painted by all layers.
  tests::AppendBe32(colr, static_cast<std::uint32_t>(paints - 34));
  if (options.refusedB) {
    colr.insert(colr.end(), {0, 3});
    tests::AppendBe32(colr, static_cast<std::uint32_t>(paintOfB - 34));
  }
  if (options.colorB) {
    colr.insert(colr.end(), {0, 3});
    tests::AppendBe32(colr, static_cast<std::uint32_t>(paints - 34));
  }
  tests::AppendBe32(colr, entries);
  for (std::size_t i = 0; i < layers; ++i) {
    tests::AppendBe32(colr, static_cast<std::uint32_t>(layer - layerList));
  }
  for (std::size_t i = 0; i < options.emptyLayers; ++i) {
    tests::AppendBe32(colr, static_cast<std::uint32_t>(emptyLayer - layerList));
  }
  if (options.refuseA) {
    tests::AppendBe32(colr, 0x7fffffff);  // Far behind the end of the table.
  }
  colr.insert(colr.end(), {1, entries, 0, 0, 0, 0});
  colr.insert(colr.end(), {10, 0, 0, 6, 0, 2, 2, 0, 0, 0x40, 0});
  if (options.emptyLayers > 0) {
    for (std::size_t i = 0; i < kTransforms; ++i) {
      colr.insert(colr.end(), {14, 0, 0, 8, 0, 0, 0, 0});
    }
    colr.insert(colr.end(), {10, 0, 0, 6, 0, 1, 2, 0, 0, 0x40, 0});  // Glyph 1 is empty.
  }
  if (options.refusedB) {
    colr.insert(colr.end(), {11, 0, 3});  // Glyph 3 draws itself.
  }
  if (options.layerShift != 0) {
    colr.insert(colr.end(), {14, 0, 0, 8});
    tests::AppendBe16(colr, static_cast<std::uint16_t>(options.layerShift));
    colr.insert(colr.end(), {0, 0, 10, 0, 0, 6, 0, 2, 2, 0, 0, 0x40, 0});
  }
  if (box) {
    colr.insert(colr.end(), {1, 0, 0, 0, 1, 0, 2, 0,
                             options.refusedB ? std::uint8_t{3} : std::uint8_t{2}, 0, 0, 12, 1});
    for (const std::int16_t side : *box) {
      tests::AppendBe16(colr, static_cast<std::uint16_t>(side));
    }
  }
  std::string positions;
  for (std::size_t i = 0; i < text.size(); ++i) {
    positions += i + 1 == text.size() ? "56" : "16 ";
  }
  const std::string part =
      options.part.empty() ? "" : "<tspan id=\"part\">" + std::string(options.part) + "</tspan>";
  return RenderScene(
      "<text id=\"probe\" y=\"80\" x=\"" + positions + "\">" + text + part + "</text>",
      /*includeSbix=*/false, "#probe", /*corruptSbixPng=*/false, /*svgGlyph=*/{},
      /*trustedFont=*/true, /*captureConversions=*/false, {{"CPAL", cpal}, {"COLR", colr}},
      maximumDecodeWork);
}

/// A box around the whole glyph.
constexpr TestClipBox kBoxAroundGlyph = {-0x4000, -0x4000, 0x4000, 0x4000};
/// A square of 80 user units above the baseline. It cuts off the part of the glyph below that.
constexpr TestClipBox kBoxAboveBaseline = {0, 0, 1280, 1280};

TEST(BitmapGlyphPaintOrderTest, ManyColorGlyphsInsideTheirClipBoxHaveExactBounds) {
  const SceneRender few = RenderLayeredColorGlyphs("AA", 15, kBoxAroundGlyph);
  const SceneRender many = RenderLayeredColorGlyphs(std::string(40, 'A'), 15, kBoxAroundGlyph);
  // Layout may spend 2^20 units of work on the bounds, and the renderer counts the same work. If
  // every box counted like a clipped one, with ten times the work of the outline instead of one and
  // a half times, the text would be past the limit.
  constexpr std::size_t kLayoutLimit = std::size_t{1} << 20u;
  EXPECT_THAT(many.stats.textGlyphDecodeWork,
              testing::AllOf(testing::Gt(kLayoutLimit * 3 / 20), testing::Lt(kLayoutLimit)));

  ASSERT_THAT(few.characterInk, testing::SizeIs(2));
  ASSERT_THAT(many.characterInk, testing::SizeIs(40));
  EXPECT_THAT(few.characterInk.back(), testing::Ne(std::nullopt));
  EXPECT_THAT(many.characterInk.back(), testing::Eq(few.characterInk.back()));
  EXPECT_THAT(many.inkBounds, testing::Eq(few.inkBounds));
}

TEST(BitmapGlyphPaintOrderTest, ClipBoxesBoundColorGlyphsPastTheWorkLimit) {
  const SceneRender many = RenderLayeredColorGlyphs(std::string(80, 'A'), 30, kBoxAboveBaseline);
  ASSERT_THAT(many.characterInk, testing::SizeIs(80));
  EXPECT_THAT(many.characterInk, testing::Not(testing::Contains(std::nullopt)));
  // The first glyph is measured. The last one is past the limit, and its extent is the box.
  EXPECT_THAT(many.characterInk.front(), testing::Not(testing::Optional(Box2d({16, 0}, {96, 80}))));
  EXPECT_THAT(many.characterInk.back(), testing::Optional(Box2d({56, 0}, {136, 80})));
  EXPECT_THAT(many.inkBounds, testing::Eq(Box2d({16, 0}, {136, 80})));
}

TEST(BitmapGlyphPaintOrderTest, FontBoundsHoldColorGlyphsWithoutAClipBoxPastTheWorkLimit) {
  // Layout measures at most 4096 layers. The renderer may decode nothing, because this is only
  // about the bounds, and drawing that many layers takes long.
  const SceneRender many = RenderLayeredColorGlyphs(std::string(80, 'A'), 60, std::nullopt,
                                                    /*maximumDecodeWork=*/1);
  ASSERT_THAT(many.characterInk, testing::SizeIs(80));
  EXPECT_THAT(many.characterInk, testing::Not(testing::Contains(std::nullopt)));
  // The box of the font goes from (0, -200) to (949, 800) in units of 1/16 pixel.
  EXPECT_THAT(many.characterInk.front(),
              testing::Not(testing::Optional(Box2d({16, 30}, {75.3125, 92.5}))));
  EXPECT_THAT(many.characterInk.back(), testing::Optional(Box2d({56, 30}, {115.3125, 92.5})));
  EXPECT_THAT(many.inkBounds, testing::Eq(Box2d({16, 30}, {115.3125, 92.5})));
}

TEST(BitmapGlyphPaintOrderTest, PlainGlyphKeepsItsBoundsPastTheWorkLimitOfColorGlyphs) {
  const SceneRender few = RenderLayeredColorGlyphs("AB", 1, kBoxAboveBaseline);
  const SceneRender many =
      RenderLayeredColorGlyphs(std::string(80, 'A') + "B", 30, kBoxAboveBaseline);
  ASSERT_THAT(few.characterInk, testing::SizeIs(2));
  ASSERT_THAT(many.characterInk, testing::SizeIs(81));
  EXPECT_THAT(few.characterInk.back(), testing::Ne(std::nullopt));
  EXPECT_THAT(many.characterInk.back(), testing::Eq(few.characterInk.back()));
}

TEST(BitmapGlyphPaintOrderTest, FontBoundsHoldColorGlyphsPastTheLimitOnPaints) {
  // Each glyph has 675 paints, but only 43 layers, and 42 of them are empty. So 80 glyphs are
  // within the limits on layers and their work, but not all paints are read.
  const auto render = [](const std::string& text) {
    return RenderLayeredColorGlyphs(text, 1, std::nullopt, std::nullopt, {.emptyLayers = 42});
  };
  const SceneRender few = render("AA");
  const SceneRender many = render(std::string(80, 'A'));
  ASSERT_THAT(few.characterInk, testing::SizeIs(2));
  ASSERT_THAT(many.characterInk, testing::SizeIs(80));
  EXPECT_THAT(many.characterInk.front(), testing::Eq(few.characterInk.front()));
  // The box of the font, as above.
  const Box2d fontBox({56, 30}, {115.3125, 92.5});
  EXPECT_THAT(few.characterInk.back(), testing::Not(testing::Optional(fontBox)));
  EXPECT_THAT(many.characterInk.back(), testing::Optional(fontBox));

  const SceneRender fewAndPlain = render("AB");
  const SceneRender manyAndPlain = render(std::string(80, 'A') + "B");
  ASSERT_THAT(fewAndPlain.characterInk, testing::SizeIs(2));
  ASSERT_THAT(manyAndPlain.characterInk, testing::SizeIs(81));
  EXPECT_THAT(fewAndPlain.characterInk.back(), testing::Ne(std::nullopt));
  EXPECT_THAT(manyAndPlain.characterInk.back(), testing::Eq(fewAndPlain.characterInk.back()));
}

TEST(BitmapGlyphPaintOrderTest, BoundsHoldTheMovedLayersOfAKnownGlyphPastTheLimitOnPaints) {
  // The layer of "A" is moved out of the box of the font. Its paints were read before the limit.
  const LayeredFontOptions options = {.emptyLayers = 42, .layerShift = 2000};
  const SceneRender few = RenderLayeredColorGlyphs("AA", 1, std::nullopt, std::nullopt, options);
  const SceneRender many =
      RenderLayeredColorGlyphs(std::string(80, 'A'), 1, std::nullopt, std::nullopt, options);
  ASSERT_THAT(few.characterInk, testing::SizeIs(2));
  ASSERT_THAT(many.characterInk, testing::SizeIs(80));
  ASSERT_THAT(few.characterInk.back(), testing::Ne(std::nullopt));
  ASSERT_THAT(many.characterInk.back(), testing::Ne(std::nullopt));
  const Box2d ink = *few.characterInk.back();
  // The box of the font around the last glyph ends at 115.3125.
  EXPECT_THAT(ink.topLeft.x, testing::Gt(115.3125));
  // The last glyph is past the limit, so its bounds are larger than its ink.
  EXPECT_THAT(many.characterInk.back(), testing::Not(testing::Optional(ink)));
  EXPECT_THAT(Box2d::Union(*many.characterInk.back(), ink), testing::Eq(*many.characterInk.back()));
}

TEST(BitmapGlyphPaintOrderTest, RefusedPaintsAreReadOnceForTheBounds) {
  // "A" is refused at the end of its 675 paints. If each of the glyphs read them again, the text
  // would be past the limit, and the last one would have the box of the font.
  const LayeredFontOptions options = {.emptyLayers = 42, .refuseA = true};
  const SceneRender few = RenderLayeredColorGlyphs("AA", 1, std::nullopt, std::nullopt, options);
  const SceneRender many =
      RenderLayeredColorGlyphs(std::string(80, 'A'), 1, std::nullopt, std::nullopt, options);
  const SceneRender plain = RenderLayeredColorGlyphs("BA", 1, std::nullopt);
  ASSERT_THAT(few.characterInk, testing::SizeIs(2));
  ASSERT_THAT(many.characterInk, testing::SizeIs(80));
  ASSERT_THAT(plain.characterInk, testing::SizeIs(2));
  EXPECT_THAT(few.characterInk.back(), testing::Ne(std::nullopt));
  EXPECT_THAT(few.characterInk.back(), testing::Eq(plain.characterInk.back()));
  EXPECT_THAT(many.characterInk.back(), testing::Eq(few.characterInk.back()));
}

TEST(BitmapGlyphPaintOrderTest, DrawingChargesThePaintsOfARefusedGlyphOnce) {
  // Both fonts refuse "A" and draw its outline, but one reads 672 more paints for that.
  const auto work = [](const std::string& text, std::uint8_t emptyLayers, bool refuseA) {
    return RenderLayeredColorGlyphs(text, 1, std::nullopt, std::nullopt,
                                    {.emptyLayers = emptyLayers, .refuseA = refuseA})
        .stats.textGlyphDecodeWork;
  };
  const auto workOfThePaints = [&](const std::string& text, bool refuseA) {
    return static_cast<std::ptrdiff_t>(work(text, /*emptyLayers=*/42, refuseA)) -
           static_cast<std::ptrdiff_t>(work(text, /*emptyLayers=*/0, refuseA));
  };
  const std::ptrdiff_t once = workOfThePaints("A", /*refuseA=*/true);
  EXPECT_THAT(once, testing::Ge(672));
  EXPECT_THAT(workOfThePaints(std::string(80, 'A'), /*refuseA=*/true), testing::Eq(once));
  // The layers of a color glyph are read and charged each time it is drawn.
  EXPECT_THAT(workOfThePaints("AA", /*refuseA=*/false),
              testing::Eq(2 * workOfThePaints("A", /*refuseA=*/false)));
}

TEST(BitmapGlyphPaintOrderTest, TooManyPaintsOfARefusedGlyphRefuseTheText) {
  const auto render = [](std::uint8_t emptyLayers, std::optional<std::size_t> maximumDecodeWork) {
    return RenderLayeredColorGlyphs("A", 1, std::nullopt, maximumDecodeWork,
                                    {.emptyLayers = emptyLayers, .refuseA = true});
  };
  const std::size_t limit = render(/*emptyLayers=*/0, std::nullopt).stats.textGlyphDecodeWork;
  EXPECT_THAT(render(/*emptyLayers=*/0, limit).stats.textMaterializationBudgetRejected,
              testing::IsFalse());

  const SceneRender refused = render(/*emptyLayers=*/42, limit);
  EXPECT_THAT(refused.stats.textMaterializationBudgetRejected, testing::IsTrue());
  const SceneRender blank = RenderScene(R"(<text x="16" y="80"></text>)", /*includeSbix=*/false);
  editor::tests::CompareBitmapToBitmap(refused.bitmap, blank.bitmap, "colr_paints_refused",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, BoundsHoldTheOutlineOfARefusedGlyphPastTheLimitOnPaints) {
  // "B" is refused, so its outline is drawn, and the small clip box does not cut it.
  constexpr TestClipBox kSmallBox = {0, 0, 16, 16};
  const LayeredFontOptions options = {.emptyLayers = 42, .refusedB = true};
  const SceneRender few = RenderLayeredColorGlyphs("AB", 1, kSmallBox, std::nullopt, options);
  const SceneRender many =
      RenderLayeredColorGlyphs(std::string(80, 'A') + "B", 1, kSmallBox, std::nullopt, options);
  ASSERT_THAT(few.characterInk, testing::SizeIs(2));
  ASSERT_THAT(many.characterInk, testing::SizeIs(81));
  ASSERT_THAT(few.characterInk.back(), testing::Ne(std::nullopt));
  ASSERT_THAT(many.characterInk.back(), testing::Ne(std::nullopt));
  const Box2d outline = *few.characterInk.back();
  EXPECT_THAT(outline.size(), testing::AllOf(testing::Field(&Vector2d::x, testing::Gt(1)),
                                             testing::Field(&Vector2d::y, testing::Gt(1))));
  EXPECT_THAT(Box2d::Union(*many.characterInk.back(), outline),
              testing::Eq(*many.characterInk.back()));
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphPastTheLimitOnPaintsIsNotConvertedWithoutItsColors) {
  const auto render = [](const std::string& text, bool colorB) {
    return RenderLayeredColorGlyphs(text, 1, std::nullopt, std::nullopt,
                                    {.emptyLayers = 42, .colorB = colorB, .part = "B"});
  };
  const std::string manyGlyphs(80, 'A');
  EXPECT_THAT(render("A", /*colorB=*/true).convertedPartOutlines, testing::Eq(0u));
  EXPECT_THAT(render(manyGlyphs, /*colorB=*/true).convertedPartOutlines, testing::Eq(0u));
  EXPECT_THAT(render(manyGlyphs, /*colorB=*/true).convertedOutlines, testing::Eq(0u));
  // A plain glyph still has its outline.
  EXPECT_THAT(render(manyGlyphs, /*colorB=*/false).convertedPartOutlines, testing::Eq(1u));
}

TEST(BitmapGlyphPaintOrderTest, TooMuchClippingRefusesTheText) {
  const SceneRender whole = RenderLayeredColorGlyphs("A", 4, kBoxAroundGlyph);
  const std::size_t plainWork = whole.stats.textGlyphDecodeWork;
  ASSERT_THAT(plainWork, testing::Gt(0u));
  EXPECT_THAT(RenderLayeredColorGlyphs("A", 4, kBoxAroundGlyph, plainWork)
                  .stats.textMaterializationBudgetRejected,
              testing::IsFalse());

  // The limit is enough to read the outlines, but not to clip them as well.
  const SceneRender refused = RenderLayeredColorGlyphs("A", 4, kBoxAboveBaseline, plainWork);
  EXPECT_THAT(refused.stats.textMaterializationBudgetRejected, testing::IsTrue());
  const SceneRender blank = RenderScene(R"(<text x="16" y="80"></text>)", /*includeSbix=*/false);
  editor::tests::CompareBitmapToBitmap(refused.bitmap, blank.bitmap, "colr_clip_refused",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphOutsideItsClipBoxDrawsNothing) {
  // The box starts at 0x4000 units, far to the right of the glyph.
  const SceneRender hidden = RenderClippedColorGlyph(R"(<text id="probe" x="16" y="80">A</text>)",
                                                     /*right256=*/0x41, /*left256=*/0x40);
  const SceneRender blank = RenderScene(R"(<text x="16" y="80"></text>)", /*includeSbix=*/false);
  editor::tests::CompareBitmapToBitmap(hidden.bitmap, blank.bitmap, "colr_clip_box_empty",
                                       editor::tests::PixelmatchIdentityParams());
}

/// Gradient of a color glyph, in font units.
struct TestGradient {
  std::uint8_t format = 4;                          ///< 4 for linear, 6 for radial.
  std::array<std::int16_t, 6> geometry{};           ///< Points and radii of the gradient table.
  std::uint8_t extend = 2;                          ///< Extend mode: 0 is pad and 2 is reflect.
  std::vector<std::int16_t> offsets = {0, 0x4000};  ///< Offsets of the stops. The first one is red,
                                                    ///< and the others have the color of the text.
  std::optional<std::array<std::int16_t, 2>> scale;  ///< Scale between outline and gradient.
  /// Whether the glyph has two more layers of the same outline. A red one is below the gradient,
  /// which moves 80 units to the right, and one in the color of the text is above it at 160 units.
  bool betweenColors = false;
};

/// Draw "A" as a version 1 color glyph with a gradient.
SceneRender RenderGradientColorGlyph(std::string_view body, const TestGradient& gradient) {
  const std::vector<std::uint8_t> cpal = {0, 0, 0,  1, 0, 1, 0, 1,    0,
                                          0, 0, 14, 0, 0, 0, 0, 0xff, 0xff};
  std::vector<std::uint8_t> colr = {
      0, 1, 0, 0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0,  // Version 1, no records of version 0.
      0, 0, 0, 34, 0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // Offsets of the lists.
      0, 0, 0, 1,  0, 2, 0, 0, 0, 10,  // Base glyph list: glyph 2 is painted by the next.
  };
  if (gradient.betweenColors) {
    colr[21] = 50;  // Offset of the layer list.
    colr.insert(colr.end(),
                {
                    1,  3,    0,    0,    0, 0,           // PaintColrLayers: layers 0 to 2.
                    0,  0,    0,    3,    0, 0,   0, 16,  // Layer list: the first layer,
                    0,  0,    0,    46,   0, 0,   0, 27,  // the gradient and the last one.
                    10, 0,    0,    6,    0, 2,           // PaintGlyph: outline of glyph 2.
                    2,  0,    0,    0x40, 0,              // PaintSolid: red.
                    14, 0,    0,    8,    0, 160, 0, 0,   // PaintTranslate.
                    10, 0,    0,    6,    0, 2,           // PaintGlyph.
                    2,  0xff, 0xff, 0x40, 0,              // PaintSolid: color of the text.
                    14, 0,    0,    8,    0, 80,  0, 0,   // PaintTranslate.
                });
  }
  colr.insert(colr.end(), {10, 0, 0, 6, 0, 2});  // PaintGlyph: outline of glyph 2.
  const auto append = [&colr](std::int16_t value) {
    colr.push_back(static_cast<std::uint8_t>(static_cast<std::uint16_t>(value) >> 8u));
    colr.push_back(static_cast<std::uint8_t>(static_cast<std::uint16_t>(value) & 0xffu));
  };
  if (gradient.scale) {
    colr.insert(colr.end(), {16, 0, 0, 8});  // PaintScale.
    append((*gradient.scale)[0]);
    append((*gradient.scale)[1]);
  }
  colr.insert(colr.end(), {gradient.format, 0, 0, 16});  // Gradient, followed by its color line.
  for (const std::int16_t value : gradient.geometry) {
    append(value);
  }
  colr.push_back(gradient.extend);
  append(static_cast<std::int16_t>(gradient.offsets.size()));
  for (std::size_t i = 0; i < gradient.offsets.size(); ++i) {
    append(gradient.offsets[i]);
    append(i == 0 ? 0 : -1);  // Palette index 0, or 0xFFFF for the color of the text.
    append(0x4000);
  }
  return RenderScene(body, /*includeSbix=*/false, /*selector=*/{}, /*corruptSbixPng=*/false,
                     /*svgGlyph=*/{}, /*trustedFont=*/true, /*captureConversions=*/false,
                     {{"CPAL", cpal}, {"COLR", colr}});
}

/// A text with a color glyph that has \p gradient. 16 font units are one user unit, and the origin
/// of the glyph is at (16, 80) with y pointing up.
RendererBitmap DrawGlyphGradient(const TestGradient& gradient, const std::string& attributes = "") {
  return RenderGradientColorGlyph(
             "<text x=\"16\" y=\"80\" " + attributes + " fill=\"blue\">A</text>", gradient)
      .bitmap;
}

/// The same text, filled with the gradient "g" of \p svgGradient.
RendererBitmap DrawSvgGradient(const std::string& svgGradient, const std::string& attributes = "") {
  return RenderScene(
             svgGradient + "<text x=\"16\" y=\"80\" " + attributes + " fill=\"url(#g)\">A</text>",
             /*includeSbix=*/false)
      .bitmap;
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphGradientLooksLikeAnSvgGradient) {
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient({.format = 4, .geometry = {80, 160, 240, 320, 240, 0}}),
      DrawSvgGradient(R"svg(<linearGradient id="g" gradientUnits="userSpaceOnUse"
                                 spreadMethod="reflect" x1="21" y1="70" x2="31" y2="60">
                               <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
                             </linearGradient>)svg"),
      "colr_linear_gradient", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient({.format = 6, .geometry = {320, 320, 32, 288, 256, 240}}),
      DrawSvgGradient(R"svg(<radialGradient id="g" gradientUnits="userSpaceOnUse"
                                 spreadMethod="reflect" fx="36" fy="60" fr="2" cx="34" cy="64"
                                 r="15">
                               <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
                             </radialGradient>)svg"),
      "colr_radial_gradient", editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, TransformBelowTheOutlineMovesTheGradientOfAColorGlyph) {
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient(
          {.format = 4, .geometry = {80, 160, 240, 320, 240, 0}, .scale = {{0x2000, 0x6000}}}),
      DrawSvgGradient(
          R"svg(<linearGradient id="g" gradientUnits="userSpaceOnUse" spreadMethod="reflect"
          x1="21" y1="70" x2="31" y2="60"
          gradientTransform="translate(16 80) scale(0.5 1.5) translate(-16 -80)">
        <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
      </linearGradient>)svg"),
      "colr_transformed_gradient", editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphGradientWithACircleOutsideTheOther) {
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient({.format = 6, .geometry = {320, 160, 64, 320, 480, 128}, .extend = 0}),
      DrawSvgGradient(
          R"svg(<radialGradient id="g" gradientUnits="userSpaceOnUse" fx="36" fy="70" fr="4"
          cx="36" cy="50" r="8">
        <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
      </radialGradient>)svg"),
      "colr_cone_gradient", editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphGradientThatShrinksToAPoint) {
  // An SVG gradient with a radius of zero is one color, so the reference ends in a tiny circle.
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient({.format = 6, .geometry = {320, 320, 240, 320, 320, 0}, .extend = 0}),
      DrawSvgGradient(
          R"svg(<radialGradient id="g" gradientUnits="userSpaceOnUse" fx="36" fy="60" fr="15"
          cx="36" cy="60" r="0.000625">
        <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
      </radialGradient>)svg"),
      "colr_shrinking_gradient", editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphGradientWithAHardEdge) {
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient({.format = 6,
                         .geometry = {320, 320, 0, 320, 320, 240},
                         .extend = 0,
                         .offsets = {0x2000, 0x2000}}),
      DrawSvgGradient(
          R"svg(<radialGradient id="g" gradientUnits="userSpaceOnUse" cx="36" cy="60" r="15">
        <stop offset="0.5" stop-color="red"/><stop offset="0.5" stop-color="blue"/>
      </radialGradient>)svg"),
      "colr_hard_edge_gradient", editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, GradientTurnsWithItsColorGlyph) {
  editor::tests::CompareBitmapToBitmap(
      DrawGlyphGradient({.format = 4, .geometry = {80, 160, 240, 320, 240, 0}}, "rotate=\"30\""),
      DrawSvgGradient(R"svg(<linearGradient id="g" gradientUnits="userSpaceOnUse"
                                 spreadMethod="reflect" x1="21" y1="70" x2="31" y2="60"
                                 gradientTransform="rotate(30 16 80)">
                               <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
                             </linearGradient>)svg",
                      "rotate=\"30\""),
      "colr_turned_gradient", editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, ColorGlyphGradientIsDrawnBetweenLayersInOneColor) {
  const SceneRender actual = RenderGradientColorGlyph(
      R"(<text x="16" y="80" fill="blue">A</text>)",
      {.format = 4, .geometry = {80, 160, 240, 320, 240, 0}, .betweenColors = true});
  const SceneRender reference = RenderScene(R"svg(
      <linearGradient id="g" gradientUnits="userSpaceOnUse" spreadMethod="reflect"
          x1="26" y1="70" x2="36" y2="60">
        <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
      </linearGradient>
      <text x="16" y="80" fill="red">A</text>
      <text x="21" y="80" fill="url(#g)">A</text>
      <text x="26" y="80" fill="blue">A</text>)svg",
                                            /*includeSbix=*/false);
  editor::tests::CompareBitmapToBitmap(actual.bitmap, reference.bitmap, "colr_gradient_layer_order",
                                       editor::tests::PixelmatchIdentityParams());
}

/// A mask that loses something shows nothing. A glyph without a width has nothing to lose.
TEST(BitmapGlyphPaintOrderTest, MaskLosesNothingToAGradientOfAColorGlyphWithoutWidth) {
  const auto render = [](const std::string& text) {
    return RenderGradientColorGlyph(
        R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="96" height="96">
          <rect width="48" height="96" fill="white"/>)svg" +
            text + R"svg(</mask><rect width="96" height="96" fill="green" mask="url(#m)"/>)svg",
        {.format = 4, .geometry = {80, 160, 240, 320, 240, 0}});
  };
  const SceneRender actual = render(
      R"svg(<text x="16" y="80" fill="blue" textLength="0"
                lengthAdjust="spacingAndGlyphs">A</text>)svg");
  editor::tests::CompareBitmapToBitmap(actual.bitmap, render("").bitmap, "colr_gradient_no_width",
                                       editor::tests::PixelmatchIdentityParams());

  const SceneRender beside = render(
      R"svg(<text x="16" y="80" fill="blue">A<tspan textLength="0"
                lengthAdjust="spacingAndGlyphs">A</tspan></text>)svg");
  const SceneRender alone = render(R"svg(<text x="16" y="80" fill="blue">A</text>)svg");
  editor::tests::CompareBitmapToBitmap(beside.bitmap, alone.bitmap,
                                       "colr_gradient_no_width_beside_a_glyph",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, GradientStopsOfColorGlyphsCountAsTextMemory) {
  // Every glyph keeps its stops until the run is drawn, so too many are refused before that.
  constexpr std::size_t kGlyphs = 1500;
  std::string positions;
  for (std::size_t i = 0; i < kGlyphs; ++i) {
    positions += "16 ";
  }
  TestGradient gradient{.format = 4, .geometry = {0, 0, 320, 0, 0, 320}};
  gradient.offsets.assign(4096, 0);
  gradient.offsets.back() = 0x4000;
  const SceneRender render = RenderGradientColorGlyph(
      "<text y=\"80\" x=\"" + positions + "\">" + std::string(kGlyphs, 'A') + "</text>", gradient);
  EXPECT_THAT(render.stats.textMaterializationBudgetRejected, testing::IsTrue());
  EXPECT_THAT(render.stats.gradientStops, testing::Eq(0u));
}

TEST(BitmapGlyphPaintOrderTest, SyntheticSmallCapsUseTheReducedBitmapStrikeAndExtent) {
  // The font has no native small caps. Its synthesized "a" should paint like a 50 px capital
  // (80% of 62.5 px) and occupy the same ink box before and after renderer admission.
  const SceneRender small = RenderScene(
      R"(<text id="probe" x="16" y="80" font-variant="small-caps">a</text>)", true, "#probe");
  const SceneRender reference =
      RenderScene(R"(<text id="probe" x="16" y="80" font-size="50">A</text>)", true, "#probe");
  ASSERT_THAT(reference.bitmapDecoded, testing::IsTrue());
  EXPECT_THAT(small.bitmapDecoded, testing::IsTrue());
  EXPECT_THAT(small.preAdmissionInkBounds, testing::Eq(reference.preAdmissionInkBounds));
  EXPECT_THAT(small.preAdmissionExtent, testing::Eq(reference.preAdmissionExtent));
  EXPECT_THAT(small.finalExtent, testing::Eq(reference.finalExtent));
  EXPECT_THAT(small.inkBounds, testing::Eq(reference.inkBounds));
  editor::tests::CompareBitmapToBitmap(small.bitmap, reference.bitmap,
                                       "synthetic_small_cap_sbix_scale",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, UnrenderableSbixPngFallsBackToScalableOutline) {
  constexpr std::string_view kScene = R"(<text id="probe" x="16" y="80">A</text>)";
  constexpr std::string_view kBlank = R"(<text id="probe" x="16" y="80"></text>)";
  const SceneRender actual =
      RenderScene(kScene, /*includeSbix=*/true, "#probe", /*corruptSbixPng=*/true);
  const SceneRender outlineReference = RenderScene(kScene, /*includeSbix=*/false, "#probe");
  const RendererBitmap blank = RenderScene(kBlank, /*includeSbix=*/false).bitmap;

  EXPECT_THAT(actual.bitmapMetricsAvailable, testing::IsTrue());
  EXPECT_THAT(actual.bitmapDecoded, testing::IsFalse());
  EXPECT_THAT(actual.scalableOutlineAvailable, testing::IsTrue());
  EXPECT_THAT(actual.preAdmissionGlyphPathBounds,
              testing::Eq(outlineReference.preAdmissionGlyphPathBounds));
  EXPECT_THAT(actual.preAdmissionInkBounds, testing::Eq(actual.inkBounds));
  EXPECT_THAT(actual.preAdmissionExtent, testing::Eq(actual.finalExtent));
  EXPECT_THAT(actual.finalExtent, testing::Eq(outlineReference.finalExtent));
  EXPECT_THAT(actual.inkBounds, testing::Eq(outlineReference.inkBounds));
  EXPECT_THAT(actual.glyphPathBounds, testing::Eq(outlineReference.glyphPathBounds));
  auto signalParams = editor::tests::PixelmatchIdentityParams();
  signalParams.maxMismatchedPixels = std::numeric_limits<int>::max();
  int outlinePixels = -1;
  editor::tests::CompareBitmapToBitmap(outlineReference.bitmap, blank,
                                       "unrenderable_sbix_outline_signal", signalParams,
                                       &outlinePixels);
  ASSERT_THAT(outlinePixels, testing::Gt(100));
  editor::tests::CompareBitmapToBitmap(actual.bitmap, outlineReference.bitmap,
                                       "unrenderable_sbix_outline_fallback",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, TextClipUsesScalableContoursEvenWhenTheGlyphPaintsABitmap) {
  constexpr std::string_view kSingle = R"svg(
    <defs><clipPath id="cut"><text x="12" y="80">A</text></clipPath></defs>
    <rect width="96" height="96" fill="lime" clip-path="url(#cut)"/>)svg";
  constexpr std::string_view kMixed = R"svg(
    <defs><clipPath id="cut"><text x="4" y="68" font-size="36"
        transform="rotate(-10 48 48)">BA</text></clipPath></defs>
    <rect width="96" height="96" fill="lime" clip-path="url(#cut)"/>)svg";
  constexpr std::string_view kWithoutA = R"svg(
    <defs><clipPath id="cut"><text x="4" y="68" font-size="36"
        transform="rotate(-10 48 48)">B</text></clipPath></defs>
    <rect width="96" height="96" fill="lime" clip-path="url(#cut)"/>)svg";
  const RendererBitmap single = RenderScene(kSingle, /*includeSbix=*/false).bitmap;
  const RendererBitmap mixed = RenderScene(kMixed, /*includeSbix=*/false).bitmap;
  auto measure = editor::tests::PixelmatchIdentityParams();
  measure.maxMismatchedPixels = std::numeric_limits<int>::max();
  int singleInk = -1;
  int addedInk = -1;
  editor::tests::CompareBitmapToBitmap(single, RenderScene("").bitmap, "sbix_single_clip_signal",
                                       measure, &singleInk);
  editor::tests::CompareBitmapToBitmap(mixed, RenderScene(kWithoutA).bitmap,
                                       "sbix_mixed_clip_signal", measure, &addedInk);
  ASSERT_THAT(singleInk, testing::Gt(100));
  ASSERT_THAT(addedInk, testing::Gt(10));
  editor::tests::CompareBitmapToBitmap(RenderScene(kSingle).bitmap, single, "sbix_scalable_clip",
                                       editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(RenderScene(kMixed).bitmap, mixed, "sbix_mixed_clip",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, UntrustedSvgGlyphDoesNotOverrideOrdinaryFontFallback) {
  constexpr std::string_view kScene = R"(<text id="probe" x="16" y="80">A</text>)";
  constexpr std::string_view kSvgGlyph = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" id="glyph2">
      <rect x="0" y="-1000" width="1000" height="1000" fill="lime"/>
    </svg>)svg";
  const SceneRender trustedOutline =
      RenderScene(kScene, /*includeSbix=*/false, "#probe", /*corruptSbixPng=*/false,
                  /*svgGlyph=*/{}, /*trustedFont=*/true, /*captureConversions=*/true);
  const SceneRender trusted = RenderScene(kScene, /*includeSbix=*/false, "#probe",
                                          /*corruptSbixPng=*/false, kSvgGlyph,
                                          /*trustedFont=*/true);
  const SceneRender untrustedOutline =
      RenderScene(kScene, /*includeSbix=*/false, "#probe", /*corruptSbixPng=*/false,
                  /*svgGlyph=*/{}, /*trustedFont=*/false, /*captureConversions=*/true);
  const SceneRender untrusted = RenderScene(kScene, /*includeSbix=*/false, "#probe",
                                            /*corruptSbixPng=*/false, kSvgGlyph,
                                            /*trustedFont=*/false,
                                            /*captureConversions=*/true);

  ASSERT_THAT(trustedOutline.scalableOutlineAvailable, testing::IsTrue());
  auto signalParams = editor::tests::PixelmatchIdentityParams();
  signalParams.maxMismatchedPixels = std::numeric_limits<int>::max();
  int svgPixels = -1;
  editor::tests::CompareBitmapToBitmap(trusted.bitmap, trustedOutline.bitmap,
                                       "trusted_svg_glyph_signal", signalParams, &svgPixels);
  ASSERT_THAT(svgPixels, testing::Gt(100));
  ExpectOutlineFallbackMatches(untrusted, untrustedOutline, "untrusted_svg_glyph_font_fallback");
  if (!IsFullTextBuiltIn()) {
    return;
  }
  ASSERT_THAT(untrusted.runs, testing::ElementsAre(testing::SizeIs(1u)));
  EXPECT_THAT(untrusted.runs[0][0].glyphIndex, testing::Eq(2));
  EXPECT_THAT(untrusted.scalableOutlineAvailable, testing::IsTrue());
  EXPECT_THAT(untrusted.runs, testing::Eq(trustedOutline.runs));
  EXPECT_THAT(untrusted.glyphPathBounds, testing::Eq(trustedOutline.glyphPathBounds));
  editor::tests::CompareBitmapToBitmap(untrusted.bitmap, trustedOutline.bitmap,
                                       "untrusted_svg_same_face_outline",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, TrustedOutsideEmSvgBoundsAndConversionAreDrawIndependent) {
  constexpr std::string_view kScene = R"(<text id="probe" x="16" y="80">A</text>)";
  constexpr std::string_view kSvgGlyph = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" id="glyph2">
      <rect x="-500" y="-1500" width="2000" height="2000" fill="lime"/>
    </svg>)svg";
  const SceneRender actual = RenderScene(kScene, /*includeSbix=*/false, "#probe",
                                         /*corruptSbixPng=*/false, kSvgGlyph,
                                         /*trustedFont=*/true, /*captureConversions=*/true);
  const Box2d expected = Box2d::FromXYWH(-15.25, -13.75, 125.0, 125.0);

  EXPECT_THAT(actual.preAdmissionInkBounds, testing::Eq(expected));
  EXPECT_THAT(actual.preAdmissionExtent, testing::Eq(expected));
  EXPECT_THAT(actual.preAdmissionPathConversionBounds, testing::IsEmpty());
  EXPECT_THAT(actual.preAdmissionOutlineConversionBounds, testing::IsEmpty());
  EXPECT_THAT(actual.inkBounds, testing::Eq(expected));
  EXPECT_THAT(actual.finalExtent, testing::Eq(expected));
  EXPECT_THAT(actual.finalPathConversionBounds, testing::IsEmpty());
  EXPECT_THAT(actual.finalOutlineConversionBounds, testing::IsEmpty());
}

TEST(BitmapGlyphPaintOrderTest, UnknownSvgBoundsKeepSameFaceOutlineGeometryAndConversion) {
  constexpr std::string_view kScene = R"(<text id="probe" x="16" y="80">A</text>)";
  constexpr std::string_view kSvgGlyph = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" id="glyph2">
      <image x="-1000" y="-2000" width="500" height="500"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGP4z8AARAwQCgAf7gP9i18U1AAAAABJRU5ErkJggg=="/>
    </svg>)svg";
  const SceneRender outline =
      RenderScene(kScene, /*includeSbix=*/false, "#probe", /*corruptSbixPng=*/false,
                  /*svgGlyph=*/{}, /*trustedFont=*/true, /*captureConversions=*/true);
  const SceneRender actual = RenderScene(kScene, /*includeSbix=*/false, "#probe",
                                         /*corruptSbixPng=*/false, kSvgGlyph,
                                         /*trustedFont=*/true, /*captureConversions=*/true);

  ASSERT_THAT(actual.scalableOutlineAvailable, testing::IsTrue());
  ExpectOutlineFallbackMatches(actual, outline, "unknown_svg_image_outline_fallback");
}

TEST(BitmapGlyphPaintOrderTest, MalformedSvgKeepsSameFaceOutlineGeometryAndConversion) {
  constexpr std::string_view kScene = R"(<text id="probe" x="16" y="80">A</text>)";
  const SceneRender outline =
      RenderScene(kScene, /*includeSbix=*/false, "#probe", /*corruptSbixPng=*/false,
                  /*svgGlyph=*/{}, /*trustedFont=*/true, /*captureConversions=*/true);
  const SceneRender actual = RenderScene(kScene, /*includeSbix=*/false, "#probe",
                                         /*corruptSbixPng=*/false, /*svgGlyph=*/"<svg",
                                         /*trustedFont=*/true, /*captureConversions=*/true);

  ASSERT_THAT(actual.scalableOutlineAvailable, testing::IsTrue());
  ExpectOutlineFallbackMatches(actual, outline, "malformed_svg_outline_fallback");
}

TEST(BitmapGlyphPaintOrderTest, TextClipUsesScalableContoursWhenTheGlyphPaintsAnSvgDocument) {
  constexpr std::string_view kClip = R"svg(
    <defs><clipPath id="cut"><text x="4" y="68" font-size="36"
        transform="rotate(-10 48 48)">BA</text></clipPath></defs>
    <rect width="96" height="96" fill="lime" clip-path="url(#cut)"/>)svg";
  constexpr std::string_view kSvgGlyph = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" id="glyph2">
      <rect x="-500" y="-1500" width="2000" height="2000" fill="red"/>
    </svg>)svg";
  const RendererBitmap outlineClip = RenderScene(kClip, /*includeSbix=*/false).bitmap;
  const RendererBitmap svgGlyphClip =
      RenderScene(kClip, /*includeSbix=*/false, /*selector=*/{}, /*corruptSbixPng=*/false,
                  kSvgGlyph, /*trustedFont=*/true)
          .bitmap;
  auto measure = editor::tests::PixelmatchIdentityParams();
  measure.maxMismatchedPixels = std::numeric_limits<int>::max();
  int clipInk = -1;
  editor::tests::CompareBitmapToBitmap(outlineClip, RenderScene("").bitmap, "svg_glyph_clip_signal",
                                       measure, &clipInk);
  ASSERT_THAT(clipInk, testing::Gt(100));
  // The document's ink reaches far outside the contour; the clip is still the contour.
  editor::tests::CompareBitmapToBitmap(svgGlyphClip, outlineClip, "svg_glyph_scalable_clip",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, SameFaceOutlineAndSbixKeepGlyphOrder) {
  const SceneRender outlineThenBitmap =
      RenderScene(R"(<text id="probe" x="16" y="80" dx="0 -37.5">BA</text>)", true, "#probe");
  const SceneRender bitmapThenOutline =
      RenderScene(R"(<text id="probe" x="16" y="80" dx="0 -59.3125">AB</text>)", true, "#probe");
  const SceneRender outlineBitmapOutline = RenderScene(
      R"(<text id="probe" x="8" y="80" dx="0 -17.5 -39.3125">BAB</text>)", true, "#probe");
  const RendererBitmap outlineThenBitmapReference =
      RenderScene(R"(<text x="16" y="80">B</text><text x="16" y="80">A</text>)").bitmap;
  const RendererBitmap bitmapThenOutlineReference =
      RenderScene(R"(<text x="16" y="80">A</text><text x="16" y="80">B</text>)").bitmap;
  const RendererBitmap outlineBitmapOutlineReference =
      RenderScene(R"(<text x="8" y="80">B</text><text x="28" y="80">A</text>)"
                  R"(<text x="48" y="80">B</text>)")
          .bitmap;
  const RendererBitmap wronglyDeferredOutlineReference =
      RenderScene(R"(<text x="28" y="80">A</text><text x="8" y="80">B</text>)"
                  R"(<text x="48" y="80">B</text>)")
          .bitmap;

  ASSERT_THAT(outlineThenBitmap.runs, testing::SizeIs(1u));
  ASSERT_THAT(outlineThenBitmap.runs[0], testing::SizeIs(2u));
  EXPECT_THAT(outlineThenBitmap.runs[0][0].glyphIndex, testing::Eq(3));
  EXPECT_THAT(outlineThenBitmap.runs[0][1].glyphIndex, testing::Eq(2));
  EXPECT_NEAR(outlineThenBitmap.runs[0][0].xPosition, outlineThenBitmap.runs[0][1].xPosition, 0.01);
  ASSERT_THAT(bitmapThenOutline.runs, testing::SizeIs(1u));
  ASSERT_THAT(bitmapThenOutline.runs[0], testing::SizeIs(2u));
  EXPECT_THAT(bitmapThenOutline.runs[0][0].glyphIndex, testing::Eq(2));
  EXPECT_THAT(bitmapThenOutline.runs[0][1].glyphIndex, testing::Eq(3));
  EXPECT_NEAR(bitmapThenOutline.runs[0][0].xPosition, bitmapThenOutline.runs[0][1].xPosition, 0.01);
  ASSERT_THAT(outlineBitmapOutline.runs, testing::SizeIs(1u));
  ASSERT_THAT(outlineBitmapOutline.runs[0], testing::SizeIs(3u));
  EXPECT_THAT(outlineBitmapOutline.runs[0][0].glyphIndex, testing::Eq(3));
  EXPECT_THAT(outlineBitmapOutline.runs[0][1].glyphIndex, testing::Eq(2));
  EXPECT_THAT(outlineBitmapOutline.runs[0][2].glyphIndex, testing::Eq(3));
  EXPECT_NEAR(outlineBitmapOutline.runs[0][0].xPosition, 8.0, 0.01);
  EXPECT_NEAR(outlineBitmapOutline.runs[0][1].xPosition, 28.0, 0.01);
  EXPECT_NEAR(outlineBitmapOutline.runs[0][2].xPosition, 48.0, 0.01);
  EXPECT_THAT(outlineBitmapOutline.stats.textUniqueOutlines,
              testing::AllOf(testing::Ge(2u), testing::Le(3u)));
  EXPECT_THAT(outlineBitmapOutline.stats.textGlyphOccurrences, testing::Eq(3u));

  auto orderingSignalParams = editor::tests::PixelmatchIdentityParams();
  orderingSignalParams.maxMismatchedPixels = std::numeric_limits<int>::max();
  int orderingSignal = -1;
  editor::tests::CompareBitmapToBitmap(outlineThenBitmapReference, bitmapThenOutlineReference,
                                       "same_face_outline_sbix_order_signal", orderingSignalParams,
                                       &orderingSignal);
  EXPECT_THAT(orderingSignal, testing::Gt(100));
  auto interiorSignalParams = editor::tests::PixelmatchIdentityParams();
  interiorSignalParams.maxMismatchedPixels = std::numeric_limits<int>::max();
  int interiorSignal = -1;
  editor::tests::CompareBitmapToBitmap(
      outlineBitmapOutlineReference, wronglyDeferredOutlineReference,
      "same_face_interior_sbix_order_signal", interiorSignalParams, &interiorSignal);
  EXPECT_THAT(interiorSignal, testing::Gt(100));
  editor::tests::CompareBitmapToBitmap(outlineThenBitmap.bitmap, outlineThenBitmapReference,
                                       "same_face_outline_then_sbix",
                                       editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(bitmapThenOutline.bitmap, bitmapThenOutlineReference,
                                       "same_face_sbix_then_outline",
                                       editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(outlineBitmapOutline.bitmap, outlineBitmapOutlineReference,
                                       "same_face_outline_sbix_outline",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, SameFaceBitmapParticipatesInFillPaintOrder) {
  struct Case {
    const char* name;
    const char* paintOrder;
    std::string reference;
  };
  // The two B outlines form a single stroke shape in one text chunk. Keep their original
  // positions (37.5 advance plus 2.5 spacing) when drawing that component independently.
  for (
      const Case& test : {
          Case{
              "fill_stroke", "fill stroke",
              R"(<text x="8" y="80" fill="red">B</text>)"
              R"(<text x="28" y="80">A</text>)"
              R"(<text x="48" y="80" fill="red">B</text>)"
              R"(<text x="8" y="80" dx="0 2.5" fill="none" stroke="blue" stroke-width="4">BB</text>)"},
          Case{
              "stroke_fill", "stroke fill",
              R"(<text x="8" y="80" dx="0 2.5" fill="none" stroke="blue" stroke-width="4">BB</text>)"
              R"(<text x="8" y="80" fill="red">B</text>)"
              R"(<text x="28" y="80">A</text>)"
              R"(<text x="48" y="80" fill="red">B</text>)"},
      }) {
    SCOPED_TRACE(test.name);
    const std::string actual =
        std::string(R"(<text id="probe" x="8" y="80" dx="0 -17.5 -39.3125" fill="red")"
                    R"( stroke="blue" stroke-width="4" paint-order=")") +
        test.paintOrder + R"(">BAB</text>)";
    editor::tests::CompareBitmapToBitmap(
        RenderScene(actual).bitmap, RenderScene(test.reference).bitmap,
        std::string("same_face_") + test.name, editor::tests::PixelmatchIdentityParams());
  }
}

TEST(BitmapGlyphPaintOrderTest, TransformedMixedRunKeepsGradientAndPatternOnItsOutlines) {
  constexpr std::string_view kPaints = R"svg(
    <defs>
      <linearGradient id="gradient" gradientUnits="userSpaceOnUse" x1="8" x2="80">
        <stop stop-color="red"/><stop offset="1" stop-color="blue"/>
      </linearGradient>
      <pattern id="pattern" patternUnits="userSpaceOnUse" width="8" height="8">
        <rect width="8" height="8" fill="navy"/><rect width="4" height="8" fill="lime"/>
      </pattern>
    </defs>)svg";
  for (const std::string name : {"gradient", "pattern"}) {
    SCOPED_TRACE(name);
    const auto render = [&](std::string_view children) {
      return RenderScene(std::string(kPaints) +
                         "<g transform='translate(6 4) scale(.875)' fill='url(#" + name + ")'>" +
                         std::string(children) + "</g>")
          .bitmap;
    };
    const auto expected = render(R"(<text x="8" y="80">B</text><text x="28" y="80">A</text>)"
                                 R"(<text x="48" y="80">B</text>)");
    const auto reversed = render(R"(<text x="28" y="80">A</text><text x="8" y="80">B</text>)"
                                 R"(<text x="48" y="80">B</text>)");
    auto paintSignalParams = editor::tests::PixelmatchIdentityParams();
    paintSignalParams.maxMismatchedPixels = std::numeric_limits<int>::max();
    int paintSignal = -1;
    editor::tests::CompareBitmapToBitmap(expected, reversed, name + "_bitmap_order_signal",
                                         paintSignalParams, &paintSignal);
    ASSERT_THAT(paintSignal, testing::Gt(100));
    const auto actual = render(R"(<text x="8" y="80" dx="0 -17.5 -39.3125">BAB</text>)");
    editor::tests::CompareBitmapToBitmap(actual, expected, name + "_bitmap_order",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(BitmapGlyphPaintOrderTest, StretchedSpaceAdvancesWithoutAnOutline) {
  constexpr std::string_view kScene = R"(
    <defs><path id="curve" d="M8 76 C24 4 72 4 88 76"/></defs>
    <text id="probe" font-size="32"><textPath href="#curve" method="stretch">B A</textPath></text>
  )";
  constexpr std::string_view kFirstOnly = R"(
    <defs><path id="curve" d="M8 76 C24 4 72 4 88 76"/></defs>
    <text font-size="32"><textPath href="#curve" method="stretch">B</textPath></text>
  )";
  const SceneRender actual = RenderScene(kScene, /*includeSbix=*/true, "#probe");
  ASSERT_THAT(actual.runs, testing::ElementsAre(testing::SizeIs(3u)));
  EXPECT_THAT(actual.runs[0][1].glyphIndex, testing::Eq(1));
  EXPECT_THAT(actual.runs[0][1].xAdvance, testing::Gt(0.0));
  const RendererBitmap expected = RenderScene(kScene, /*includeSbix=*/false).bitmap;
  auto trailingInkParams = editor::tests::PixelmatchIdentityParams();
  trailingInkParams.maxMismatchedPixels = std::numeric_limits<int>::max();
  int trailingInk = -1;
  editor::tests::CompareBitmapToBitmap(expected, RenderScene(kFirstOnly).bitmap, "after_space_ink",
                                       trailingInkParams, &trailingInk);
  ASSERT_THAT(trailingInk, testing::Gt(0));
  editor::tests::CompareBitmapToBitmap(actual.bitmap, expected, "stretched_space",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphPaintOrderTest, StretchedTextPathUsesScalableOutlineInsteadOfSbixStrike) {
  constexpr std::string_view kScene = R"(
    <defs><path id="curve" d="M8 76 C24 4 72 4 88 76"/></defs>
    <text id="probe"><textPath href="#curve" method="stretch">A</textPath></text>
  )";
  constexpr std::string_view kBlank =
      R"(<defs><path id="curve" d="M8 76 C24 4 72 4 88 76"/></defs><text id="probe"/>)";
  const SceneRender outlineReference = RenderScene(kScene, /*includeSbix=*/false, "#probe");
  const SceneRender bitmapFace = RenderScene(kScene, /*includeSbix=*/true, "#probe");
  ASSERT_THAT(outlineReference.runs, testing::ElementsAre(testing::SizeIs(1u)));
  ASSERT_THAT(bitmapFace.runs, testing::ElementsAre(testing::SizeIs(1u)));
  EXPECT_THAT(outlineReference.runs[0][0].glyphIndex, testing::Eq(2));
  EXPECT_THAT(bitmapFace.runs[0][0].glyphIndex, testing::Eq(2));
  EXPECT_NEAR(outlineReference.runs[0][0].xAdvance, bitmapFace.runs[0][0].xAdvance, 1e-6);
  auto outlineInkParams = editor::tests::PixelmatchIdentityParams();
  outlineInkParams.maxMismatchedPixels = std::numeric_limits<int>::max();
  int outlineInk = -1;
  editor::tests::CompareBitmapToBitmap(
      outlineReference.bitmap, RenderScene(kBlank, /*includeSbix=*/false, "#probe").bitmap,
      "stretched_sbix_outline_signal", outlineInkParams, &outlineInk);
  EXPECT_THAT(outlineInk, testing::Gt(100));
  editor::tests::CompareBitmapToBitmap(bitmapFace.bitmap, outlineReference.bitmap,
                                       "stretched_sbix_uses_outline",
                                       editor::tests::PixelmatchIdentityParams());
}

}  // namespace
}  // namespace donner::svg
