#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/StringUtils.h"
#include "donner/base/Vector2.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/css/FontFace.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/FontCatalogTypes.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/BitmapGlyphSilhouette.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg {
namespace {

/// One color glyph for U+1F601 in a CBDT strike of 109 pixels per em, with no outline table.
constexpr std::string_view kCbdtFont =
    "donner/svg/text/tests/font_decoder_corpus/bitmap_emoji_subset.ttf";
/// CFF outlines plus opaque sbix strikes of 64, 128, 256 and 512 pixels per em for the letter A.
constexpr std::string_view kSbixFont =
    "third_party/resvg-test-suite/fonts/case-scoped/text/color-font/sbix/CFF-and-SBIX.otf";

std::vector<std::uint8_t> LoadFont(std::string_view path) {
  std::ifstream input(Runfiles::instance().Rlocation(std::string(path)), std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

/// The sbix font as a face without outlines: the CFF table is renamed to an unknown tag and the
/// header no longer announces CFF outlines.
std::vector<std::uint8_t> LoadSbixFontWithoutOutlines() {
  std::vector<std::uint8_t> bytes = LoadFont(kSbixFont);
  constexpr std::array<std::uint8_t, 4> kCff = {'C', 'F', 'F', ' '};
  constexpr std::array<std::uint8_t, 4> kTrueTypeHeader = {0, 1, 0, 0};
  const auto cff = std::search(bytes.begin(), bytes.end(), kCff.begin(), kCff.end());
  if (cff == bytes.end()) {
    ADD_FAILURE() << "The sbix font has no CFF table record";
    return {};
  }
  *(cff + 3) = 'x';
  std::copy(kTrueTypeHeader.begin(), kTrueTypeHeader.end(), bytes.begin());
  return bytes;
}

/// A 256 by 256 document with \p body, whose text uses \p font at 109 units per em by default.
std::optional<SVGDocument> DocumentWithFont(std::string_view body, std::vector<std::uint8_t> font) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  const std::string source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256")svg"
      R"svg( font-size="109" font-family="Bitmap">)svg" +
      std::string(body) + "</svg>";
  auto parsed = parser::SVGParser::ParseSVG(source, warnings);
  if (parsed.hasError()) {
    ADD_FAILURE() << "Could not parse the clip scene: " << parsed.error().reason;
    return std::nullopt;
  }
  SVGDocument document = std::move(parsed.result());

  css::FontFaceSource fontSource;
  fontSource.kind = css::FontFaceSource::Kind::Data;
  fontSource.payload = std::make_shared<const std::vector<std::uint8_t>>(std::move(font));
  fontSource.trusted = true;
  css::FontFace face;
  face.familyName = RcString("Bitmap");
  face.sources.push_back(std::move(fontSource));
  Registry& registry = document.registry();
  auto& manager = registry.ctx().contains<FontManager>()
                      ? registry.ctx().get<FontManager>()
                      : registry.ctx().emplace<FontManager>(registry);
  manager.addFontFace(face);
  return document;
}

/// A document filled with a lime rect that is clipped to #cut, whose content is \p clip.
/// \p clipAttributes are added to the clipPath element.
std::optional<SVGDocument> ClipDocument(std::string_view clip, std::vector<std::uint8_t> font,
                                        std::string_view clipAttributes = {},
                                        std::string_view rectClip = "url(#cut)") {
  return DocumentWithFont(
      R"svg(<defs><clipPath id="cut" )svg" + std::string(clipAttributes) + ">" + std::string(clip) +
          R"svg(</clipPath></defs><rect width="256" height="256" fill="lime" clip-path=")svg" +
          std::string(rectClip) + R"svg("/>)svg",
      std::move(font));
}

RendererBitmap Draw(SVGDocument& document) {
  const auto renderer = CreateActiveRendererInstance();
  if (!renderer) {
    ADD_FAILURE() << "No renderer for the active backend";
    return {};
  }
  RendererDriver(*renderer).draw(document);
  return SnapshotActiveFrame(*renderer);
}

/// The decoded strike of the only glyph of the first text element of a drawn document, along with
/// its origin.
struct PlacedStrike {
  TextBackend::BitmapGlyph bitmap;
  Vector2d origin;

  /// Whether the texel holding the point at \p offset from the glyph origin is not fully
  /// transparent.
  bool isInked(const Vector2d& offset) const {
    const double column = std::floor((offset.x - bitmap.bearingX) / bitmap.scale);
    const double row = std::floor((offset.y + bitmap.bearingY) / bitmap.scale);
    return column >= 0 && row >= 0 && column < bitmap.width && row < bitmap.height &&
           alphaAt(static_cast<std::size_t>(column), static_cast<std::size_t>(row)) != 0;
  }

  std::uint8_t alphaAt(std::size_t column, std::size_t row) const {
    return bitmap.rgbaPixels[(row * static_cast<std::size_t>(bitmap.width) + column) * 4 + 3];
  }

  std::vector<std::uint8_t> alphas() const {
    std::vector<std::uint8_t> result;
    for (std::size_t offset = 3; offset < bitmap.rgbaPixels.size(); offset += 4) {
      result.push_back(bitmap.rgbaPixels[offset]);
    }
    return result;
  }
};

/// Finds the strike that the only glyph of a drawn document's text is drawn from.
std::optional<PlacedStrike> DrawnStrike(SVGDocument& document) {
  auto access = document.writeAccess();
  const auto text = document.querySelector("text");
  if (!text) {
    ADD_FAILURE() << "The clip scene has no text";
    return std::nullopt;
  }
  const TextEngine& engine = document.registry().ctx().get<TextEngine>();
  const auto& runs = engine.ensureComputedTextGeometryComponent(text->entityHandle()).runs;
  if (runs.size() != 1 || runs[0].glyphs.size() != 1) {
    ADD_FAILURE() << "Expected one run with one glyph";
    return std::nullopt;
  }
  const TextGlyph& glyph = runs[0].glyphs[0];
  const FontHandle font = glyph.font ? glyph.font : runs[0].font;
  EXPECT_THAT(engine.isBitmapOnly(font), testing::IsTrue());
  auto bitmap = engine.bitmapGlyph(font, glyph.glyphIndex,
                                   engine.scaleForPixelHeight(font, runs[0].usedFontSizePx));
  if (!bitmap) {
    ADD_FAILURE() << "The font has no strike for glyph " << glyph.glyphIndex;
    return std::nullopt;
  }
  return PlacedStrike{std::move(*bitmap), Vector2d(glyph.xPosition, glyph.yPosition)};
}

/// \p unclipped with every pixel whose center is not \p inside made transparent.
RendererBitmap KeepPixels(RendererBitmap unclipped,
                          const std::function<bool(const Vector2d&)>& inside) {
  const std::size_t rowBytes = unclipped.rowBytes != 0
                                   ? unclipped.rowBytes
                                   : static_cast<std::size_t>(unclipped.dimensions.x) * 4;
  for (int y = 0; y < unclipped.dimensions.y; ++y) {
    for (int x = 0; x < unclipped.dimensions.x; ++x) {
      if (!inside(Vector2d(x + 0.5, y + 0.5))) {
        const std::size_t offset =
            static_cast<std::size_t>(y) * rowBytes + static_cast<std::size_t>(x) * 4;
        std::fill_n(unclipped.pixels.begin() + static_cast<std::ptrdiff_t>(offset), 4,
                    std::uint8_t{0});
      }
    }
  }
  return unclipped;
}

/**
 * Checks that clipping to \p clip keeps exactly the pixels inside its glyph's strike, or inside
 * \p sibling. Every scene maps texel edges to pixel edges, so no pixel is partially covered.
 *
 * @param label Names the comparison artifacts.
 * @param clip Content of the clipPath, with one single-glyph text element.
 * @param textFromCanvas Maps a canvas point to the coordinates of the text element.
 * @param font Font file bytes.
 * @param strikeScale User units per texel that the scene must draw the strike with.
 * @param clipAttributes Attributes of the clipPath.
 * @param glyphFromOffset Maps an offset from the glyph origin to an unrotated one.
 * @param sibling Whether another child of the clipPath covers a canvas point.
 */
void ExpectClipsToStrike(
    std::string_view label, std::string_view clip,
    const std::function<Vector2d(const Vector2d&)>& textFromCanvas, std::vector<std::uint8_t> font,
    double strikeScale = 1.0, std::string_view clipAttributes = {},
    const std::function<Vector2d(const Vector2d&)>& glyphFromOffset = std::identity(),
    const std::function<bool(const Vector2d&)>& sibling = [](const Vector2d&) { return false; }) {
  SCOPED_TRACE(label);
  auto clipped = ClipDocument(clip, font, clipAttributes);
  auto unclipped = ClipDocument(clip, std::move(font), clipAttributes, "none");
  ASSERT_THAT(clipped, testing::Ne(std::nullopt));
  ASSERT_THAT(unclipped, testing::Ne(std::nullopt));
  const RendererBitmap actual = Draw(*clipped);
  const RendererBitmap everything = Draw(*unclipped);
  ASSERT_THAT(everything.empty(), testing::IsFalse());
  const auto strike = DrawnStrike(*clipped);
  ASSERT_THAT(strike, testing::Ne(std::nullopt));
  ASSERT_THAT(strike->bitmap.scale, testing::DoubleNear(strikeScale, 1e-6));
  ASSERT_THAT(strike->alphas(), testing::Contains(255));

  const RendererBitmap expected = KeepPixels(everything, [&](const Vector2d& canvas) {
    return sibling(canvas) ||
           strike->isInked(glyphFromOffset(textFromCanvas(canvas) - strike->origin));
  });
  editor::tests::CompareBitmapToBitmap(actual, expected, label,
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(BitmapGlyphClipTest, CbdtTextClipsToEveryTexelThatIsNotFullyTransparent) {
  constexpr std::string_view kClip = R"(<text x="60" y="150">&#x1F601;</text>)";
  // The strike has transparent corners, translucent edges and an opaque middle, so its silhouette
  // differs from its bounding box and from its opaque texels.
  auto document = ClipDocument(kClip, LoadFont(kCbdtFont));
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  Draw(*document);
  const auto strike = DrawnStrike(*document);
  ASSERT_THAT(strike, testing::Ne(std::nullopt));
  ASSERT_THAT(strike->alphas(),
              testing::AllOf(testing::Contains(0),
                             testing::Contains(testing::AllOf(testing::Gt(0), testing::Lt(255))),
                             testing::Contains(255)));

  ExpectClipsToStrike("bitmap_clip_cbdt", kClip, std::identity(), LoadFont(kCbdtFont));
}

TEST(BitmapGlyphClipTest, SbixTextWithoutOutlinesClipsToItsStrike) {
  // The largest strike, of 512 pixels per em, is drawn at 64 user units per em.
  ExpectClipsToStrike("bitmap_clip_sbix", R"(<text x="80" y="160" font-size="64">A</text>)",
                      std::identity(), LoadSbixFontWithoutOutlines(), 64.0 / 512.0);
}

TEST(BitmapGlyphClipTest, TextTransformAppliesToTheSilhouette) {
  const auto undoQuarterTurn = [](const Vector2d& canvas) {
    return Vector2d(canvas.y, 256.0 - canvas.x);
  };
  ExpectClipsToStrike(
      "bitmap_clip_quarter_turn",
      R"svg(<text x="60" y="150" transform="matrix(0 1 -1 0 256 0)">&#x1F601;</text>)svg",
      undoQuarterTurn, LoadFont(kCbdtFont));

  const auto undoMagnification = [](const Vector2d& canvas) { return canvas * 0.5; };
  ExpectClipsToStrike("bitmap_clip_magnified",
                      R"svg(<text x="20" y="100" transform="scale(2)">&#x1F601;</text>)svg",
                      undoMagnification, LoadFont(kCbdtFont));
}

TEST(BitmapGlyphClipTest, GlyphRotationAppliesToTheSilhouette) {
  ExpectClipsToStrike("bitmap_clip_glyph_rotation",
                      R"(<text x="100" y="100" rotate="90">&#x1F601;</text>)", std::identity(),
                      LoadFont(kCbdtFont), 1.0, {},
                      [](const Vector2d& offset) { return Vector2d(offset.y, -offset.x); });
}

TEST(BitmapGlyphClipTest, ObjectBoundingBoxUnitsApplyToTheSilhouette) {
  ExpectClipsToStrike(
      "bitmap_clip_object_bounding_box",
      R"svg(<text x="60" y="150" transform="scale(0.00390625)">&#x1F601;</text>)svg",
      std::identity(), LoadFont(kCbdtFont), 1.0, R"(clipPathUnits="objectBoundingBox")");
}

TEST(BitmapGlyphClipTest, ClipRuleDoesNotChangeTheSilhouette) {
  ExpectClipsToStrike("bitmap_clip_evenodd",
                      R"(<text x="60" y="150" clip-rule="evenodd">&#x1F601;</text>)",
                      std::identity(), LoadFont(kCbdtFont));
}

TEST(BitmapGlyphClipTest, SilhouetteIsUnitedWithSiblingShapes) {
  const auto insideRect = [](const Vector2d& canvas) {
    return canvas.x > 40 && canvas.x < 100 && canvas.y > 100 && canvas.y < 200;
  };
  ExpectClipsToStrike(
      "bitmap_clip_sibling",
      R"(<rect x="40" y="100" width="60" height="100"/><text x="60" y="150">&#x1F601;</text>)",
      std::identity(), LoadFont(kCbdtFont), 1.0, {}, std::identity(), insideRect);
}

/// Draws \p body and \p expectedBody with the sbix font and compares the results.
void ExpectDrawsTheSame(std::string_view label, std::string_view body,
                        std::string_view expectedBody) {
  SCOPED_TRACE(label);
  auto document = DocumentWithFont(body, LoadSbixFontWithoutOutlines());
  auto expected = DocumentWithFont(expectedBody, LoadSbixFontWithoutOutlines());
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  ASSERT_THAT(expected, testing::Ne(std::nullopt));
  editor::tests::CompareBitmapToBitmap(Draw(*document), Draw(*expected), label,
                                       editor::tests::PixelmatchIdentityParams());
}

/// Compares \p body, drawn with the sbix font, with an empty picture.
void ExpectDrawsNothing(std::string_view label, std::string_view body) {
  ExpectDrawsTheSame(label, body, "");
}

/// The RGBA components of the pixel of \p bitmap at (\p x, \p y).
std::vector<std::uint8_t> PixelAt(const RendererBitmap& bitmap, int x, int y) {
  if (x >= bitmap.dimensions.x || y >= bitmap.dimensions.y) {
    ADD_FAILURE() << "The picture has no pixel at (" << x << ", " << y << ")";
    return {};
  }
  const std::size_t rowBytes =
      bitmap.rowBytes != 0 ? bitmap.rowBytes : static_cast<std::size_t>(bitmap.dimensions.x) * 4;
  const auto pixel = bitmap.pixels.begin() + static_cast<std::ptrdiff_t>(y * rowBytes + x * 4);
  return {pixel, pixel + 4};
}

/// Checks that \p body draws an opaque lime pixel inside the glyph of SmallGlyph().
void ExpectDrawsSmallGlyph(std::string_view body) {
  auto document = DocumentWithFont(body, LoadSbixFontWithoutOutlines());
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  const RendererBitmap bitmap = Draw(*document);
  ASSERT_THAT(bitmap.dimensions, testing::Eq(Vector2i(256, 256)));
  EXPECT_THAT(PixelAt(bitmap, 90, 150), testing::ElementsAre(0, 255, 0, 255));
}

/// A text element whose only glyph is an opaque square with its lower left corner at (80, 160).
std::string SmallGlyph(int fontSize) {
  return R"svg(<text x="80" y="160" font-size=")svg" + std::to_string(fontSize) +
         R"svg(">A</text>)svg";
}

/// Font sizes of the glyphs in SpendDecodeLimit(). Each size is a separate 1 MiB decode of the
/// largest strike and counts twice, so these 32 use up the 64 MiB that one render may decode.
constexpr int kFirstDecodedSize = 33;
constexpr int kLastDecodedSize = 64;
/// Font size of a glyph whose strike SpendDecodeLimit() does not decode.
constexpr int kOtherSize = 128;

/// Clips an empty group to text that uses up the decode limit.
std::string SpendDecodeLimit() {
  std::string glyphs;
  for (int size = kFirstDecodedSize; size <= kLastDecodedSize; ++size) {
    glyphs += R"svg(<tspan font-size=")svg" + std::to_string(size) + R"svg(">A</tspan>)svg";
  }
  return R"svg(<defs><clipPath id="spend"><text y="100">)svg" + glyphs +
         R"svg(</text></clipPath></defs><g clip-path="url(#spend)"/>)svg";
}

/// A lime rect clipped to a rect that is itself clipped to \p inner.
std::string NestedClip(std::string_view inner) {
  return R"svg(<defs><clipPath id="inner">)svg" + std::string(inner) +
         R"svg(</clipPath><clipPath id="cut">
         <rect width="256" height="256" clip-path="url(#inner)"/></clipPath></defs>
         <rect width="256" height="256" fill="lime" clip-path="url(#cut)"/>)svg";
}

constexpr std::string_view kSpace = R"svg(<text x="80" y="160" xml:space="preserve"> </text>)svg";

TEST(BitmapGlyphClipTest, NestedClipTextOverTheDecodeLimitHidesTheOuterShape) {
  const std::string nested = NestedClip(SmallGlyph(kOtherSize));
  // The glyph clips normally as long as the limit is not used up.
  ExpectDrawsSmallGlyph(nested);

  ExpectDrawsNothing("bitmap_clip_nested_over_limit", SpendDecodeLimit() + nested);
}

TEST(BitmapGlyphClipTest, NestedClipTextOfOneSpaceHidesTheOuterShape) {
  ExpectDrawsNothing("bitmap_clip_nested_space", NestedClip(kSpace));
}

TEST(BitmapGlyphClipTest, SpaceInTheClipOfAClipPathHidesItsShapes) {
  ExpectDrawsNothing("bitmap_clip_space_on_clip_path",
                     R"svg(<defs><clipPath id="inner">)svg" + std::string(kSpace) +
                         R"svg(</clipPath><clipPath id="cut" clip-path="url(#inner)">
                         <rect width="256" height="256"/></clipPath></defs>
                         <rect width="256" height="256" fill="lime" clip-path="url(#cut)"/>)svg");
}

/// A filtered rect whose feImage element references a lime rect clipped to a glyph of \p fontSize.
/// \p name makes the ids unique.
std::string FeImageFragment(const std::string& name, int fontSize) {
  return R"svg(<defs><clipPath id="cut-)svg" + name + R"svg(">)svg" + SmallGlyph(fontSize) +
         R"svg(</clipPath><rect id="piece-)svg" + name +
         R"svg(" width="256" height="256" fill="lime" clip-path="url(#cut-)svg" + name +
         R"svg()"/><filter id="filter-)svg" + name +
         R"svg(" filterUnits="userSpaceOnUse" x="0" y="0" width="256" height="256">
         <feImage href="#piece-)svg" +
         name + R"svg("/></filter></defs><rect width="8" height="8" filter="url(#filter-)svg" +
         name + R"svg()"/>)svg";
}

TEST(BitmapGlyphClipTest, FeImageFragmentsShareTheDecodeLimitOfTheirRender) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  const std::string decoded = FeImageFragment("decoded", kLastDecodedSize);
  const std::string other = FeImageFragment("other", kOtherSize);
  // Both fragments draw as long as the limit is not used up.
  ExpectDrawsSmallGlyph(decoded);
  ExpectDrawsSmallGlyph(other);

  // With the limit used up, the first one still draws, because its strike is already decoded.
  ExpectDrawsTheSame("bitmap_clip_fe_image_over_limit", SpendDecodeLimit() + decoded + other,
                     decoded);
}

/// Supplies the CBDT font to every document, including embedded ones, like an installed font.
class InstalledBitmapFont final : public FontFamilyProvider {
public:
  InstalledBitmapFont() : previous_(FontManager::DefaultFontProvider()) {
    FontManager::SetDefaultFontProvider(this);
  }
  ~InstalledBitmapFont() override { FontManager::SetDefaultFontProvider(previous_); }

  InstalledBitmapFont(const InstalledBitmapFont&) = delete;
  InstalledBitmapFont& operator=(const InstalledBitmapFont&) = delete;

  std::vector<FontFamilyInfo> families() const override { return {{.family = "Bitmap"}}; }

  bool hasFamily(std::string_view family) const override {
    return StringUtils::Equals<StringComparison::IgnoreCase>(family, std::string_view("Bitmap"));
  }

  std::vector<std::uint8_t> loadFamilyData(std::string_view family,
                                           const FontFaceRequest&) const override {
    return hasFamily(family) ? LoadFont(kCbdtFont) : std::vector<std::uint8_t>();
  }

private:
  const FontFamilyProvider* previous_;
};

/// Clips a lime rect to one CBDT glyph. \p id makes otherwise equal documents distinct.
std::string EmojiClip(std::string_view id) {
  return R"svg(<defs><clipPath id=")svg" + std::string(id) +
         R"svg("><text y="110" font-family="Bitmap" font-size="109">&#x1F601;</text></clipPath>
         </defs><rect width="136" height="136" fill="lime" clip-path="url(#)svg" +
         std::string(id) + R"svg()"/>)svg";
}

/// An image element at \p x and of height \p height that embeds an SVG document with EmojiClip().
/// \p rootAttributes are added to the root of the embedded document.
std::string EmbeddedEmojiClip(std::string_view id, int x, int height,
                              std::string_view rootAttributes) {
  constexpr std::string_view kHexDigits = "0123456789ABCDEF";
  const std::string source = R"svg(<svg xmlns="http://www.w3.org/2000/svg" )svg" +
                             std::string(rootAttributes) + ">" + EmojiClip(id) + "</svg>";
  std::string encoded;
  for (const char character : source) {
    const auto byte = static_cast<std::uint8_t>(character);
    encoded += '%';
    encoded += kHexDigits[byte >> 4];
    encoded += kHexDigits[byte & 15];
  }
  return R"svg(<image x=")svg" + std::to_string(x) + R"svg(" width="136" height=")svg" +
         std::to_string(height) + R"svg(" href="data:image/svg+xml,)svg" + encoded + R"svg("/>)svg";
}

/// A 420 by 136 document with \p body, whose document family may decode \p decodeLimit bytes for
/// clips in one frame.
std::optional<SVGDocument> DocumentWithDecodeLimit(std::string_view body, std::size_t decodeLimit) {
  components::DocumentResourceFamilyBudget::Limits limits;
  limits.clipBitmapDecodeBytes = decodeLimit;
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget =
      std::make_shared<components::DocumentResourceFamilyBudget>(limits);
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="420" height="136">)svg" +
          std::string(body) + "</svg>",
      warnings, parser::SVGParser::Options(), std::move(settings));
  if (parsed.hasError()) {
    ADD_FAILURE() << "Could not parse the scene: " << parsed.error().reason;
    return std::nullopt;
  }
  return std::move(parsed.result());
}

/// Bytes that the current render tree of \p document decoded for its clips.
std::size_t DecodedBytes(const SVGDocument& document) {
  // An embedded document accepts reads only while it is locked.
  const DocumentReadAccess access = document.readAccess();
  const auto* budget = document.registry().ctx().find<BitmapSilhouetteBudget>();
  return budget ? BitmapSilhouetteBudget().decodedBytesLeft - budget->decodedBytesLeft : 0;
}

/// Sum of DecodedBytes() over the SVG documents embedded in \p document.
std::size_t EmbeddedDecodedBytes(SVGDocument& document) {
  std::size_t total = 0;
  for (const auto [entity, image] :
       document.registry().view<const components::LoadedSVGImageComponent>().each()) {
    if (image.subDocument) {
      total += DecodedBytes(SVGDocument::CreateFromHandle(image.subDocument));
    }
  }
  return total;
}

/// Bytes that EmojiClip() decodes.
std::size_t EmojiDecodeBytes() {
  auto document =
      DocumentWithDecodeLimit(EmojiClip("only"), BitmapSilhouetteBudget().decodedBytesLeft);
  if (!document) {
    return 0;
  }
  Draw(*document);
  return DecodedBytes(*document);
}

/// Draws \p body twice with a shared limit of \p decodeLimit and expects \p expectedBody each time.
/// Returns the bytes that the embedded documents decoded.
std::size_t ExpectDrawsWithinDecodeLimit(std::string_view label, std::string_view body,
                                         std::size_t decodeLimit, std::string_view expectedBody) {
  SCOPED_TRACE(label);
  auto document = DocumentWithDecodeLimit(body, decodeLimit);
  auto expected = DocumentWithDecodeLimit(expectedBody, BitmapSilhouetteBudget().decodedBytesLeft);
  if (!document || !expected) {
    return 0;
  }
  const RendererBitmap expectedBitmap = Draw(*expected);
  for (const std::string_view frame : {"_first_frame", "_second_frame"}) {
    editor::tests::CompareBitmapToBitmap(Draw(*document), expectedBitmap,
                                         std::string(label) + std::string(frame),
                                         editor::tests::PixelmatchIdentityParams());
  }
  return EmbeddedDecodedBytes(*document);
}

TEST(BitmapGlyphClipTest, EmbeddedDocumentsShareTheDecodeLimitOfTheirFrame) {
  const InstalledBitmapFont font;
  const std::size_t emoji = EmojiDecodeBytes();
  ASSERT_THAT(emoji, testing::Gt(0u));
  constexpr std::string_view kSize = R"(width="136" height="136")";
  const std::string firstTwo =
      EmbeddedEmojiClip("a", 0, 136, kSize) + EmbeddedEmojiClip("b", 140, 136, kSize);
  const std::string third = EmbeddedEmojiClip("c", 280, 136, kSize);

  // All three draw when the limit has room for them.
  EXPECT_THAT(ExpectDrawsWithinDecodeLimit("bitmap_clip_embedded_within_limit", firstTwo + third,
                                           3 * emoji, firstTwo + third),
              testing::Eq(3 * emoji));

  EXPECT_THAT(ExpectDrawsWithinDecodeLimit("bitmap_clip_embedded_over_limit", firstTwo + third,
                                           3 * emoji - 1, firstTwo),
              testing::Eq(2 * emoji));
}

TEST(BitmapGlyphClipTest, RebuildsOfOneEmbeddedDocumentShareTheDecodeLimitOfTheirFrame) {
  const InstalledBitmapFont font;
  const std::size_t emoji = EmojiDecodeBytes();
  ASSERT_THAT(emoji, testing::Gt(0u));
  // Without a size of its own, the embedded document is laid out again for each image size.
  const std::string large = EmbeddedEmojiClip("a", 0, 136, "");
  const std::string small = EmbeddedEmojiClip("a", 140, 130, "");

  ExpectDrawsWithinDecodeLimit("bitmap_clip_rebuilt_within_limit", large + small, 2 * emoji,
                               large + small);
  ExpectDrawsWithinDecodeLimit("bitmap_clip_rebuilt_over_limit", large + small, 2 * emoji - 1,
                               large);
}

/// A mask that hides an emoji shows its element around the emoji. If a limit refused the emoji, the
/// whole element is hidden, or the mask would show what the emoji hides.
TEST(BitmapGlyphClipTest, MaskHidesItsElementIfALimitRefusedAGlyphOfItsClips) {
  const InstalledBitmapFont font;
  const std::size_t emoji = EmojiDecodeBytes();
  ASSERT_THAT(emoji, testing::Gt(0u));
  const std::vector<std::uint8_t> hidden = {0, 0, 0, 0};
  const std::vector<std::uint8_t> lime = {0, 255, 0, 255};
  struct Case {
    std::string_view label;
    std::size_t decodeLimit;
    bool hidesAll;
  };
  const Case cases[] = {
      {"within the limit", emoji, false},
      {"over the limit", emoji - 1, true},
  };
  for (const Case& c : cases) {
    for (const std::string_view clip : {"url(#emoji)", "url(#outer)"}) {
      SCOPED_TRACE(testing::Message() << c.label << ", " << clip);
      auto document = DocumentWithDecodeLimit(
          R"svg(<defs><clipPath id="emoji">
            <text y="110" font-family="Bitmap" font-size="109">&#x1F601;</text></clipPath>
            <clipPath id="outer"><rect width="136" height="136" clip-path="url(#emoji)"/></clipPath>
            <mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="136" height="136">
              <rect width="136" height="136" fill="white"/>
              <rect width="136" height="136" fill="black" clip-path=")svg" +
              std::string(clip) + R"svg("/></mask></defs>
            <rect width="136" height="136" fill="lime" mask="url(#m)"/>)svg",
          c.decodeLimit);
      ASSERT_THAT(document, testing::Ne(std::nullopt));
      // The second frame uses the clips that were prepared for the first one.
      for (const std::string_view frame : {"first frame", "second frame"}) {
        SCOPED_TRACE(frame);
        const RendererBitmap bitmap = Draw(*document);
        if (c.hidesAll) {
          RendererBitmap transparent = bitmap;
          std::fill(transparent.pixels.begin(), transparent.pixels.end(), std::uint8_t{0});
          editor::tests::CompareBitmapToBitmap(bitmap, transparent, "mask_with_a_refused_emoji",
                                               editor::tests::PixelmatchIdentityParams());
        } else {
          EXPECT_THAT(PixelAt(bitmap, 68, 60), testing::ElementsAreArray(hidden));
          EXPECT_THAT(PixelAt(bitmap, 2, 2), testing::ElementsAreArray(lime));
        }
      }
    }
  }
}

/// Composites two embedded documents that are in different tiles, because the element between them
/// has a layer. Returns the bytes that they decoded.
std::size_t CompositeEmbeddedClips(std::size_t decodeLimit) {
  constexpr std::string_view kSize = R"(width="136" height="136")";
  auto document = DocumentWithDecodeLimit(
      EmbeddedEmojiClip("a", 0, 136, kSize) +
          R"svg(<rect id="layer" x="140" width="136" height="136" fill="blue"/>)svg" +
          EmbeddedEmojiClip("b", 280, 136, kSize),
      decodeLimit);
  const auto renderer = CreateActiveRendererInstance();
  if (!document || !renderer) {
    ADD_FAILURE() << "No document or no renderer for the active backend";
    return 0;
  }
  compositor::CompositorConfig config;
  config.complexityBucketing = false;
  config.mandatoryHintScope = compositor::MandatoryHintScope::FilterOnly;
  config.immediateStaticSpans = false;
  config.dynamicImmediateStaticSpans = false;
  compositor::CompositorController compositor(*document, *renderer, config);
  const auto layer = document->querySelector("#layer");
  if (!layer) {
    ADD_FAILURE() << "The scene has no layer element";
    return 0;
  }
  const auto promoted = compositor.promoteEntity(layer->unsafeEntityHandle().entity());
  EXPECT_THAT(promoted.promotedLayer(), testing::IsTrue());
  compositor.renderFrame(RenderViewport{Vector2i(420, 136)});
  EXPECT_THAT(compositor.lastRenderFrameStats().immediateTileCount, testing::Eq(1))
      << "The layer is one tile";
  EXPECT_THAT(compositor.lastRenderFrameStats().cachedTileCount, testing::Eq(2))
      << "The drawing before the layer and the drawing after it are separate tiles";
  return EmbeddedDecodedBytes(*document);
}

TEST(BitmapGlyphClipTest, TilesOfACompositedFrameShareTheDecodeLimit) {
  const InstalledBitmapFont font;
  const std::size_t emoji = EmojiDecodeBytes();
  ASSERT_THAT(emoji, testing::Gt(0u));

  EXPECT_THAT(CompositeEmbeddedClips(2 * emoji), testing::Eq(2 * emoji));
  EXPECT_THAT(CompositeEmbeddedClips(2 * emoji - 1), testing::Eq(emoji));
}

TEST(BitmapGlyphClipTest, EveryPreparationWithoutADrawStartsWithTheFullDecodeLimit) {
  const InstalledBitmapFont font;
  const std::size_t emoji = EmojiDecodeBytes();
  ASSERT_THAT(emoji, testing::Gt(0u));
  auto document = DocumentWithDecodeLimit(EmojiClip("only"), emoji);
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  ParseWarningSink warnings = ParseWarningSink::Disabled();

  RendererUtils::prepareDocumentForRendering(*document, /*verbose=*/false, warnings);
  EXPECT_THAT(DecodedBytes(*document), testing::Eq(emoji));

  document->registry().ctx().get<components::RenderingContext>().invalidateRenderTree();
  ASSERT_THAT(DecodedBytes(*document), testing::Eq(0u));
  RendererUtils::prepareDocumentForRendering(*document, /*verbose=*/false, warnings);
  EXPECT_THAT(DecodedBytes(*document), testing::Eq(emoji));
}

}  // namespace
}  // namespace donner::svg
