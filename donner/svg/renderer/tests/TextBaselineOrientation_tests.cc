/// @file
/// Baseline alignment, vertical orientation and letter spacing of parsed text, on both text
/// backends. Positions follow from Source Sans Pro's own metrics: 1000 units per em, ascent 1024,
/// descent -400, and a `BASE` table whose ideographic baseline is -170 and whose roman baseline
/// is 0. At `font-size: 100px` one unit is 0.1px.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <map>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/css/FontFace.h"
#include "donner/svg/SVG.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/TextBackendFull.h"
#include "donner/svg/text/TextBackendSimple.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/tests/SfntTableTestUtils.h"

namespace donner::svg {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::DoubleNear;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Not;
using ::testing::Pair;
using ::testing::Pointwise;
using ::testing::SizeIs;

constexpr double kTolerance = 0.02;

constexpr std::string_view kSourceSans = "SourceSansPro-Regular.ttf";
constexpr std::string_view kMplus = "MPLUS1p-Regular.ttf";
constexpr std::string_view kAmiri = "Amiri-Regular.ttf";
constexpr std::string_view kNotoMono = "NotoMono-Regular.ttf";
constexpr std::string_view kNotoEmoji = "NotoEmoji-Regular.ttf";
constexpr std::string_view kTwemoji =
    "case-scoped/text/color-font/svg-font/TwitterColorEmoji.subset.ttf";

enum class Backend : uint8_t { Simple, Full };

/// Origin and rotation of a placed glyph.
struct Placement {
  Vector2d origin;
  double degrees = 0;

  friend std::ostream& operator<<(std::ostream& os, const Placement& value) {
    return os << value.origin << " rotated " << value.degrees;
  }
};

MATCHER_P(PlacedNear, tolerance, "") {
  const Placement& actual = std::get<0>(arg);
  const Placement& expected = std::get<1>(arg);
  *result_listener << "actual " << actual << ", expected " << expected;
  return (actual.origin - expected.origin).length() <= tolerance &&
         std::abs(actual.degrees - expected.degrees) <= 1e-6;
}

struct LaidOutText {
  std::vector<TextGlyph> glyphs;
  /// Start of every character with its rotation, then the end of every character.
  std::vector<Placement> characterEdges;
  /// Ink bounds of every character. Unlike the start position, they do not depend on the direction
  /// of the character or on the glyph origin of its orientation.
  std::vector<Box2d> characterInk;

  std::vector<Placement> placements() const {
    std::vector<Placement> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back({Vector2d(glyph.xPosition, glyph.yPosition), glyph.rotateDegrees});
    }
    return result;
  }

  std::vector<int> glyphIndices() const {
    std::vector<int> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back(glyph.glyphIndex);
    }
    return result;
  }

  std::vector<double> rotations() const {
    std::vector<double> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back(glyph.rotateDegrees);
    }
    return result;
  }

  /// Vertical centers of the ink of every character.
  std::vector<double> inkCenters() const {
    std::vector<double> result;
    for (const Box2d& ink : characterInk) {
      result.push_back((ink.topLeft.y + ink.bottomRight.y) / 2);
    }
    return result;
  }

  std::vector<double> yPositions() const {
    std::vector<double> result;
    for (const TextGlyph& glyph : glyphs) {
      result.push_back(glyph.yPosition);
    }
    return result;
  }
};

/// Bytes of a font of the resvg test suite.
std::vector<uint8_t> ReadFont(std::string_view fontFile) {
  const std::string path =
      Runfiles::instance().Rlocation("third_party/resvg-test-suite/fonts/" + std::string(fontFile));
  // One read of the whole file: every layout reads its font again, and a sanitizer makes a read
  // byte by byte slower than the layout.
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(path, error);
  if (error) {
    ADD_FAILURE() << path << ": " << error.message();
    return {};
  }
  std::vector<uint8_t> bytes(size);
  std::ifstream input(path, std::ios::binary);
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
  EXPECT_THAT(bytes, testing::Not(testing::IsEmpty())) << path;
  EXPECT_THAT(input.gcount(), testing::Eq(static_cast<std::streamsize>(size))) << path;
  return bytes;
}

/// A substitution of a generated font: \ref glyphs, in logical order, become \ref result.
struct Substitution {
  std::string_view feature;
  std::vector<uint16_t> glyphs;
  uint16_t result;
};

void AppendTag(std::vector<uint8_t>& bytes, std::string_view tag) {
  bytes.insert(bytes.end(), tag.begin(), tag.end());
}

/// A lookup of a `GSUB` or `GPOS` table, with the only feature that applies it.
struct FeatureLookup {
  std::string_view feature;
  std::vector<uint8_t> bytes;
};

/// A `GSUB` or `GPOS` table that applies \p featureLookups in that order to text in \p script.
std::vector<uint8_t> LayoutTable(const std::vector<FeatureLookup>& featureLookups,
                                 std::string_view script = "DFLT") {
  std::map<std::string_view, std::vector<uint16_t>> lookupsByFeature;
  std::vector<uint8_t> lookups;
  std::vector<size_t> lookupOffsets;
  for (const FeatureLookup& lookup : featureLookups) {
    lookupsByFeature[lookup.feature].push_back(static_cast<uint16_t>(lookupOffsets.size()));
    lookupOffsets.push_back(2 + 2 * featureLookups.size() + lookups.size());
    lookups.insert(lookups.end(), lookup.bytes.begin(), lookup.bytes.end());
  }

  // One script with every feature in its default language.
  const auto featureCount = static_cast<uint16_t>(lookupsByFeature.size());
  std::vector<uint8_t> scripts;
  tests::AppendBe16(scripts, 1);
  AppendTag(scripts, script);
  for (const uint16_t value :
       {uint16_t{8}, uint16_t{4}, uint16_t{0}, uint16_t{0}, uint16_t{0xffff}, featureCount}) {
    tests::AppendBe16(scripts, value);
  }
  for (uint16_t index = 0; index < featureCount; ++index) {
    tests::AppendBe16(scripts, index);
  }

  std::vector<uint8_t> records;
  std::vector<uint8_t> features;
  for (const auto& [tag, indices] : lookupsByFeature) {
    AppendTag(records, tag);
    tests::AppendBe16(records, static_cast<uint16_t>(2 + 6 * featureCount + features.size()));
    tests::AppendBe16(features, 0);
    tests::AppendBe16(features, static_cast<uint16_t>(indices.size()));
    for (const uint16_t index : indices) {
      tests::AppendBe16(features, index);
    }
  }

  constexpr size_t kHeaderSize = 10;
  const size_t featureList = kHeaderSize + scripts.size();
  const size_t lookupList = featureList + 2 + records.size() + features.size();
  std::vector<uint8_t> table;
  for (const size_t value : {size_t{1}, size_t{0}, kHeaderSize, featureList, lookupList}) {
    tests::AppendBe16(table, static_cast<uint16_t>(value));
  }
  table.insert(table.end(), scripts.begin(), scripts.end());
  tests::AppendBe16(table, featureCount);
  table.insert(table.end(), records.begin(), records.end());
  table.insert(table.end(), features.begin(), features.end());
  tests::AppendBe16(table, static_cast<uint16_t>(featureLookups.size()));
  for (const size_t offset : lookupOffsets) {
    tests::AppendBe16(table, static_cast<uint16_t>(offset));
  }
  table.insert(table.end(), lookups.begin(), lookups.end());
  return table;
}

/// A `GSUB` table with one ligature lookup for each of \p substitutions, in that order.
std::vector<uint8_t> SubstitutionTable(const std::vector<Substitution>& substitutions) {
  std::vector<FeatureLookup> lookups;
  for (const Substitution& substitution : substitutions) {
    FeatureLookup& lookup = lookups.emplace_back(FeatureLookup{substitution.feature, {}});
    // The lookup, its subtable at 8, and in the subtable the coverage at 8 and the ligatures at 14.
    for (const int value :
         {4, 0, 1, 8, 1, 8, 1, 14, 1, 1, int{substitution.glyphs.front()}, 1, 4,
          int{substitution.result}, static_cast<int>(substitution.glyphs.size())}) {
      tests::AppendBe16(lookup.bytes, static_cast<uint16_t>(value));
    }
    for (size_t i = 1; i < substitution.glyphs.size(); ++i) {
      tests::AppendBe16(lookup.bytes, substitution.glyphs[i]);
    }
  }
  return LayoutTable(lookups);
}

/// Kerning of two glyphs of right-to-left text, in logical order.
struct RightToLeftKerning {
  uint16_t first;
  uint16_t second;
  int16_t value;
};

/// A `GPOS` table that kerns right-to-left text in \p script as such fonts do: \p pairs change the
/// placement and the advance of their first glyph, which is on the right.
std::vector<uint8_t> RightToLeftKerningTable(std::string_view script,
                                             const std::vector<RightToLeftKerning>& pairs) {
  std::vector<FeatureLookup> lookups;
  for (const RightToLeftKerning& pair : pairs) {
    FeatureLookup& lookup = lookups.emplace_back(FeatureLookup{"kern", {}});
    // The lookup, its subtable at 8, and in the subtable the coverage at 12 and the pairs at 18.
    for (const int value : {2, 0, 1, 8, 1, 12, 5, 0, 1, 18, 1, 1, int{pair.first}, 1,
                            int{pair.second}, int{pair.value}, int{pair.value}}) {
      tests::AppendBe16(lookup.bytes, static_cast<uint16_t>(value));
    }
  }
  return LayoutTable(lookups, script);
}

/// A `cmap` table that maps each character to a glyph.
std::vector<uint8_t> CharacterMapTable(const std::map<char32_t, uint16_t>& glyphs) {
  std::vector<uint8_t> table;
  for (const uint16_t value : {0, 1, 3, 10, 0, 12, 12, 0}) {
    tests::AppendBe16(table, value);
  }
  const auto count = static_cast<uint32_t>(glyphs.size());
  for (const uint32_t value : {16 + 12 * count, uint32_t{0}, count}) {
    tests::AppendBe32(table, value);
  }
  for (const auto& [character, glyph] : glyphs) {
    for (const uint32_t value :
         {static_cast<uint32_t>(character), static_cast<uint32_t>(character), uint32_t{glyph}}) {
      tests::AppendBe32(table, value);
    }
  }
  return table;
}

/// Source Sans Pro with only the given characters and substitutions.
std::vector<uint8_t> GeneratedFont(const std::map<char32_t, uint16_t>& glyphs,
                                   const std::vector<Substitution>& substitutions) {
  return tests::WithSfntTable(
      tests::WithSfntTable(ReadFont(kSourceSans), "cmap", CharacterMapTable(glyphs)), "GSUB",
      SubstitutionTable(substitutions));
}

/// A `BASE` table whose default script has a hanging baseline at 600 and a mathematical one at 350.
std::vector<uint8_t> HangingAndMathematicalBaselines() {
  std::vector<uint8_t> table;
  const auto append = [&](std::initializer_list<uint16_t> values) {
    for (const uint16_t value : values) {
      tests::AppendBe16(table, value);
    }
  };
  // The header, the horizontal axis at 8, and its tags at 12.
  append({1, 0, 8, 0, 4, 14, 2});
  AppendTag(table, "hang");
  AppendTag(table, "math");
  // The scripts at 22, the values of the only one, and two coordinates.
  append({1});
  AppendTag(table, "DFLT");
  append({8, 2, 0, 2, 8, 12, 1, 600, 1, 350});
  return table;
}

class TextBaselineOrientationTest : public testing::TestWithParam<Backend> {
protected:
  /// Lays out \p text, the first `<text>` element of a document, in \p fontFile.
  LaidOutText layout(std::string_view text, std::string_view fontFile = kSourceSans) const {
    return layoutWithFont(text, ReadFont(fontFile));
  }

  /// Lays out \p text, the first `<text>` element of a document, in the font \p fontBytes.
  /// \p fallbackBytes, when given, is the font of the family `Fallback Face`.
  LaidOutText layoutWithFont(std::string_view text, std::vector<uint8_t> fontBytes,
                             std::vector<uint8_t> fallbackBytes = {}) const {
    return layoutWithFaces(text, [&](FontManager& fonts) {
      addFace(fonts, "Test Face", std::move(fontBytes));
      if (!fallbackBytes.empty()) {
        addFace(fonts, "Fallback Face", std::move(fallbackBytes));
      }
    });
  }

  /// Lays out \p text with a family of two faces, each with its `unicode-range`.
  LaidOutText layoutWithRanges(std::string_view text, std::vector<uint8_t> firstBytes,
                               std::vector<css::UnicodeRange> firstRange,
                               std::vector<uint8_t> secondBytes,
                               std::vector<css::UnicodeRange> secondRange) const {
    return layoutWithFaces(text, [&](FontManager& fonts) {
      addFace(fonts, "Test Face", std::move(firstBytes), std::move(firstRange));
      addFace(fonts, "Test Face", std::move(secondBytes), std::move(secondRange));
    });
  }

private:
  /// Lays out \p text with the faces that \p addFaces adds to a \ref FontManager.
  template <typename AddFaces>
  LaidOutText layoutWithFaces(std::string_view text, const AddFaces& addFaces) const {
    const std::string source =
        "<svg xmlns='http://www.w3.org/2000/svg' width='800' height='800' font-family='Test Face'>"
        "<path id='line' d='M0 0H500'/>" +
        std::string(text) + "</svg>";
    ParseWarningSink warnings;
    auto parsed = parser::SVGParser::ParseSVG(source, warnings);
    if (parsed.hasError()) {
      ADD_FAILURE() << parsed.error();
      return {};
    }
    SVGDocument document = std::move(parsed).result();
    Registry& registry = document.registry();
    FontManager fonts(registry);
    addFaces(fonts);
    TextEngine engine(fonts, registry, makeBackend(fonts, registry));

    const EntityHandle root = document.querySelector("text")->unsafeEntityHandle();
    engine.prepareForElement(root, warnings);
    resolveFills(registry, root);
    const auto& geometry = engine.ensureComputedTextGeometryComponent(root);
    LaidOutText result;
    for (const TextRun& run : geometry.runs) {
      result.glyphs.insert(result.glyphs.end(), run.glyphs.begin(), run.glyphs.end());
    }
    for (const auto& character : geometry.characters) {
      result.characterEdges.push_back({character.startPosition, character.rotation});
      result.characterInk.push_back(character.extent);
    }
    for (const auto& character : geometry.characters) {
      result.characterEdges.push_back({character.endPosition, character.rotation});
    }
    return result;
  }

  /// Gives the spans of \p root their fill colors, as the renderer does before it lays text out.
  /// The engine shapes neighboring spans together only if their paint is the same.
  static void resolveFills(Registry& registry, EntityHandle root) {
    for (auto& span : registry.get<components::ComputedTextComponent>(root.entity()).spans) {
      const auto* style = registry.try_get<components::ComputedStyleComponent>(span.sourceEntity);
      if (!style || !style->properties()) {
        continue;
      }
      const PaintServer fill = style->properties()->fill.get().value();
      if (fill.is<PaintServer::Solid>()) {
        span.resolvedFill = fill.get<PaintServer::Solid>();
        span.hasComputedPaint = true;
      }
    }
  }

  static std::unique_ptr<TextBackend> makeBackend(FontManager& fonts, Registry& registry) {
    if (GetParam() == Backend::Full) {
      return std::make_unique<TextBackendFull>(fonts, registry);
    }
    return std::make_unique<TextBackendSimple>(fonts, registry);
  }

  static void addFace(FontManager& fonts, std::string_view family, std::vector<uint8_t> bytes,
                      std::vector<css::UnicodeRange> unicodeRange = {}) {
    css::FontFaceSource source;
    source.kind = css::FontFaceSource::Kind::Data;
    source.payload = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
    source.trusted = true;
    css::FontFace face;
    face.familyName = RcString(family);
    face.sources.push_back(std::move(source));
    face.unicodeRange = std::move(unicodeRange);
    fonts.addFontFace(face);
  }
};

INSTANTIATE_TEST_SUITE_P(Backends, TextBaselineOrientationTest,
                         testing::Values(Backend::Simple, Backend::Full), [](const auto& info) {
                           return info.param == Backend::Full ? "Full" : "Simple";
                         });

TEST_P(TextBaselineOrientationTest, IdeographicBaselineComesFromTheFont) {
  EXPECT_THAT(layout("<text font-size='100' dominant-baseline='ideographic'>A</text>").yPositions(),
              ElementsAre(DoubleNear(-17.0, kTolerance)));
  EXPECT_THAT(layout("<text font-size='100'><tspan alignment-baseline='ideographic'>A</tspan>"
                     "</text>")
                  .yPositions(),
              ElementsAre(DoubleNear(-17.0, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, HangingAndMathematicalBaselinesComeFromTheFont) {
  const auto place = [&](std::string_view baseline, std::vector<uint8_t> font) {
    return layoutWithFont(
               "<text font-size='100' dominant-baseline='" + std::string(baseline) + "'>A</text>",
               std::move(font))
        .yPositions();
  };
  const std::vector<uint8_t> font =
      tests::WithSfntTable(ReadFont(kSourceSans), "BASE", HangingAndMathematicalBaselines());
  EXPECT_THAT(place("hanging", font), ElementsAre(DoubleNear(60.0, kTolerance)));
  EXPECT_THAT(place("mathematical", font), ElementsAre(DoubleNear(35.0, kTolerance)));

  // Without them the baselines are 0.8 and 0.5 of the ascent, which is 1024.
  EXPECT_THAT(place("hanging", ReadFont(kSourceSans)), ElementsAre(DoubleNear(81.92, kTolerance)));
  EXPECT_THAT(place("mathematical", ReadFont(kSourceSans)),
              ElementsAre(DoubleNear(51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, CentralBaselineIsHalfAnEmAboveTheIdeographicOne) {
  EXPECT_THAT(layout("<text font-size='100' dominant-baseline='central'>A</text>").yPositions(),
              ElementsAre(DoubleNear(33.0, kTolerance)));
  EXPECT_THAT(layout("<text font-size='100'><tspan alignment-baseline='central'>A</tspan></text>")
                  .yPositions(),
              ElementsAre(DoubleNear(33.0, kTolerance)));
}

/// Text of `A` at 100px, whose line spans [-102.4, 40], followed by a 50px `b`.
std::string LineRelativeText(std::string_view shift) {
  return "<text font-size='100'>A<tspan font-size='50' baseline-shift='" + std::string(shift) +
         "'>b</tspan></text>";
}

TEST_P(TextBaselineOrientationTest, BaselineShiftTopAlignsWithTheLineOverEdge) {
  EXPECT_THAT(layout(LineRelativeText("top")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, BaselineShiftCenterAlignsWithTheLineCenter) {
  EXPECT_THAT(layout(LineRelativeText("center")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-15.6, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, BaselineShiftBottomAlignsWithTheLineUnderEdge) {
  EXPECT_THAT(layout(LineRelativeText("bottom")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(20.0, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftsAlignLayoutBoundsWithLeading) {
  // Half of the leading, `line-height` less ascent and descent, is on each side of a box.
  struct Case {
    std::string_view textLineHeight;
    std::string_view spanLineHeight;
    double top;
    double center;
    double bottom;
  };
  for (const Case& c : {
           // The line spans [-131.2, 68.8] and `b` spans [-65.6, 34.4].
           Case{"2", "inherit", -65.6, -15.6, 34.4},
           // Both boxes are 200px high; `b` spans [-115.6, 84.4].
           Case{"200px", "inherit", -15.6, -15.6, -15.6},
           // Negative leading: the line spans [-81.2, 18.8] and `b` spans [-40.6, 9.4].
           Case{"1", "inherit", -40.6, -15.6, 9.4},
           // A percentage is inherited as the length that it gives in the text element.
           Case{"200%", "inherit", -15.6, -15.6, -15.6},
           Case{"200%", "200%", -65.6, -15.6, 34.4},
           // The line spans [-102.4, 40] and `b` spans [-25.6, -5.6].
           Case{"normal", "20px", -76.8, -15.6, 45.6},
       }) {
    SCOPED_TRACE(std::string(c.textLineHeight) + " / " + std::string(c.spanLineHeight));
    const auto place = [&](std::string_view shift) {
      return layout("<text font-size='100' style='line-height:" + std::string(c.textLineHeight) +
                    "'>A<tspan font-size='50' style='line-height:" + std::string(c.spanLineHeight) +
                    "' baseline-shift='" + std::string(shift) + "'>b</tspan></text>")
          .yPositions();
    };
    EXPECT_THAT(place("top"),
                ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(c.top, kTolerance)));
    EXPECT_THAT(place("center"),
                ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(c.center, kTolerance)));
    EXPECT_THAT(place("bottom"),
                ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(c.bottom, kTolerance)));
  }
}

TEST_P(TextBaselineOrientationTest, NormalLineHeightEnclosesFallbackGlyphs) {
  // U+3042 comes from M+ 1p, whose ascent is 1075 and whose descent is -320.
  const auto place = [&](std::string_view lineHeight, std::string_view content) {
    return layoutWithFont("<text font-family='Test Face, Fallback Face' font-size='100' " +
                              std::string("style='line-height:") + std::string(lineHeight) + "'>" +
                              std::string(content) + "</text>",
                          ReadFont(kSourceSans), ReadFont(kMplus))
        .yPositions();
  };
  // The fallback glyph raises the top of the line from 102.4 to 107.5.
  constexpr std::string_view kFallbackOnLine =
      "A&#x3042;<tspan font-size='50' baseline-shift='top'>b</tspan>";
  EXPECT_THAT(place("normal", kFallbackOnLine),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(0.0, kTolerance),
                          DoubleNear(-56.3, kTolerance)));
  // The fallback glyph ends 32 below its baseline. A box with only fallback glyphs still contains a
  // strut of its own font, which ends 40 below, as the line does.
  EXPECT_THAT(place("normal", "A<tspan baseline-shift='bottom'>&#x3042;</tspan>"),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(0.0, kTolerance)));

  // Any other line height uses only the first available font.
  EXPECT_THAT(place("2", kFallbackOnLine),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(0.0, kTolerance),
                          DoubleNear(-65.6, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftsAlignEachLineOfReorderedText) {
  // `ab` and `cd` belong to one element, on lines whose tallest boxes differ: `H` is 102.4 above
  // the baseline of the first line, and U+3042 of M+ 1p is 53.75 above that of the second.
  constexpr std::string_view kContent =
      "<tspan font-size='100'>H</tspan>"
      "<tspan font-size='20' baseline-shift='top'>ab&#10;cd</tspan>A&#x3042;";
  for (const std::string_view order : {"", "direction='rtl' unicode-bidi='bidi-override'"}) {
    SCOPED_TRACE(order);
    const auto text = layoutWithFont(
        "<text font-family='Test Face, Fallback Face' font-size='50' style='white-space:pre' " +
            std::string(order) + ">" + std::string(kContent) + "</text>",
        ReadFont(kSourceSans), ReadFont(kMplus));
    // The start of each of the 8 characters, then the end of each.
    ASSERT_THAT(text.characterEdges, SizeIs(16));
    const auto y = [&](size_t character) { return text.characterEdges[character].origin.y; };
    const double secondLine = y(6);
    EXPECT_THAT(secondLine, testing::Gt(50.0));
    EXPECT_THAT(y(0), DoubleNear(0.0, kTolerance));
    EXPECT_THAT(y(7), DoubleNear(secondLine, kTolerance));
    // The 20px box is 20.48 high above its baseline.
    EXPECT_THAT(y(1), DoubleNear(-81.92, kTolerance));
    EXPECT_THAT(y(2), DoubleNear(-81.92, kTolerance));
    EXPECT_THAT(y(4) - secondLine, DoubleNear(-33.27, kTolerance));
    EXPECT_THAT(y(5) - secondLine, DoubleNear(-33.27, kTolerance));
  }
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftMovesNestedContentAsOneUnit) {
  EXPECT_THAT(layout("<text font-size='100'>A<tspan font-size='50' baseline-shift='top'>b"
                     "<tspan font-size='20'>c</tspan></tspan></text>")
                  .yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-51.2, kTolerance),
                          DoubleNear(-51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, TallLineRelativeContentGrowsTheLineAwayFromItsEdge) {
  const auto tall = [](std::string_view shift) {
    return "<text font-size='50'>a<tspan font-size='100' baseline-shift='" + std::string(shift) +
           "'>B</tspan></text>";
  };
  EXPECT_THAT(layout(tall("top")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(51.2, kTolerance)));
  EXPECT_THAT(layout(tall("bottom")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-20.0, kTolerance)));
  EXPECT_THAT(layout(tall("center")).yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(15.6, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, RelativePositionsKeepLineRelativeContentOnItsLine) {
  EXPECT_THAT(
      layout("<text font-size='100'>A<tspan dy='30' font-size='50' baseline-shift='top'>b</tspan>"
             "</text>")
          .yPositions(),
      ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-21.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftAppliesOnATextPath) {
  EXPECT_THAT(layout("<text font-size='100'><textPath href='#line'>A<tspan font-size='50' "
                     "baseline-shift='top'>b</tspan></textPath></text>")
                  .yPositions(),
              ElementsAre(DoubleNear(0.0, kTolerance), DoubleNear(-51.2, kTolerance)));
}

TEST_P(TextBaselineOrientationTest, LineRelativeShiftMeasuresVerticalLinesFromTheCentralBaseline) {
  const auto x = [&](std::string_view shift) {
    const auto text = layout(
        "<text font-size='100' writing-mode='vertical-rl'>A<tspan font-size='50' baseline-shift='" +
        std::string(shift) + "'>b</tspan></text>");
    return text.glyphs.size() == 2 ? text.glyphs[1].xPosition : NAN;
  };
  // Relative to the central baseline the line spans [-73, 69.4] and `b` spans [-36.5, 34.7].
  const double unshifted = x("0");
  EXPECT_THAT(x("top") - unshifted, DoubleNear(34.7, kTolerance));
  EXPECT_THAT(x("bottom") - unshifted, DoubleNear(-36.5, kTolerance));
}

TEST_P(TextBaselineOrientationTest, MixedOrientationFollowsTheUnicodeProperty) {
  // U+00A9 and U+2460 are upright (U); U+FF71 and U+2190 are rotated (R).
  EXPECT_THAT(layout("<text font-size='20' writing-mode='vertical-rl'>&#xA9;&#x2460;&#xFF71;"
                     "&#x2190;</text>",
                     kMplus)
                  .rotations(),
              ElementsAre(0.0, 0.0, 90.0, 90.0));
}

TEST_P(TextBaselineOrientationTest, ZeroSizedTextKeepsTheOrientationOfItsCharacters) {
  // No glyph is shaped, so U+201C has no vertical alternate.
  const LaidOutText text =
      layout("<text font-size='0' writing-mode='vertical-rl'>&#x201C;&#x3042;A</text>");
  EXPECT_THAT(text.rotations(), ElementsAre(90.0, 0.0, 90.0));
  EXPECT_THAT(text.yPositions(), Each(DoubleNear(0.0, 1e-9)));
}

TEST_P(TextBaselineOrientationTest, BracketsRotateWithoutAVerticalAlternate) {
  // U+300C is `Tr`. The font has a `vert` alternate for it, which only the full backend applies.
  const double expected = GetParam() == Backend::Full ? 0.0 : 90.0;
  EXPECT_THAT(
      layout("<text font-size='20' writing-mode='vertical-rl'>&#x300C;</text>", kMplus).rotations(),
      ElementsAre(expected));
}

TEST_P(TextBaselineOrientationTest, CombiningMarksTakeTheOrientationOfTheirBase) {
  // U+201C is `Tr`. Source Sans Pro has no `vert` alternate for it and M PLUS 1p has one.
  constexpr std::string_view kText =
      "<text font-size='20' writing-mode='vertical-rl'>&#x201C;&#x301;</text>";
  EXPECT_THAT(layout(kText).rotations(), AllOf(SizeIs(2), Each(90.0)));
  EXPECT_THAT(layout(kText, kMplus).rotations(),
              AllOf(SizeIs(2), Each(GetParam() == Backend::Full ? 0.0 : 90.0)));
}

TEST_P(TextBaselineOrientationTest, MarksOnUprightCharactersArePlacedOnThem) {
  // U+00A9 and U+3042 are upright, and the marks alone would be rotated.
  for (const auto& [base, font] : {std::pair{std::string_view("&#xA9;"), kSourceSans},
                                   std::pair{std::string_view("&#x3042;"), kMplus}}) {
    SCOPED_TRACE(base);
    const auto layoutWithMarks = [&](std::string_view marks) {
      return layout("<text x='100' y='100' font-size='40' writing-mode='vertical-rl'>" +
                        std::string(base) + std::string(marks) + "A</text>",
                    font);
    };
    const LaidOutText plain = layoutWithMarks("");
    ASSERT_THAT(plain.glyphs, SizeIs(2));
    const LaidOutText marked = layoutWithMarks("&#x301;&#x301;");
    ASSERT_THAT(marked.glyphs, SizeIs(4));
    EXPECT_THAT(marked.rotations(), ElementsAre(0.0, 0.0, 0.0, 90.0));

    std::vector<Placement> actual = marked.placements();
    const Placement onBase = plain.placements()[0];
    std::vector<Placement> expected = {onBase, onBase, onBase, plain.placements()[1]};
    if (GetParam() == Backend::Full) {
      // The font positions the marks, so only the characters around them are known.
      actual = {actual[0], actual[3]};
      expected = {expected[0], expected[3]};
    }
    EXPECT_THAT(actual, Pointwise(PlacedNear(kTolerance), expected));
  }
}

TEST_P(TextBaselineOrientationTest, MarksTakeTheOrientationOfTheirBaseWhateverTheirOwn) {
  struct Case {
    std::string_view font;
    std::string_view text;
    std::string_view equivalentOrientation;
    size_t fullBackendGlyphs;
  };
  for (const Case& test : {
           // This font gives the accent an advance.
           Case{kNotoMono, "&#xA9;&#x301;&#xA9;", "upright", 3},
           // The enclosing keycap is upright by itself, and the digit is rotated. The full backend
           // applies the font's ligature for the two.
           Case{kNotoEmoji, "1&#x20E3;1", "sideways", 2},
       }) {
    SCOPED_TRACE(test.text);
    const auto layoutOriented = [&](std::string_view orientation) {
      return layout(
          "<text x='100' y='100' font-size='40' writing-mode='vertical-rl' "
          "text-orientation='" +
              std::string(orientation) + "'>" + std::string(test.text) + "</text>",
          test.font);
    };
    const LaidOutText mixed = layoutOriented("mixed");
    const LaidOutText uniform = layoutOriented(test.equivalentOrientation);
    ASSERT_THAT(uniform.placements(),
                SizeIs(GetParam() == Backend::Full ? test.fullBackendGlyphs : 3u));
    EXPECT_THAT(mixed.rotations(), testing::ElementsAreArray(uniform.rotations()));
    EXPECT_THAT(mixed.placements(), Pointwise(PlacedNear(kTolerance), uniform.placements()));
  }
}

TEST_P(TextBaselineOrientationTest, RotatedQuotationMarksShapeLikeSidewaysText) {
  // Neither font has a `vert` alternate of the quotation marks, so every character rotates.
  for (const std::string_view content :
       {"&#x201C;&#x301;", "&#x201C;&#x301;&#x301;", "&#x201C;x&#x301;AVA&#x201D;"}) {
    for (const std::string_view fontFile : {kNotoMono, kSourceSans}) {
      SCOPED_TRACE(std::string(content) + " in " + std::string(fontFile));
      const auto place = [&](std::string_view orientation) {
        return layout("<text font-size='100' writing-mode='vertical-rl' text-orientation='" +
                          std::string(orientation) + "'>" + std::string(content) + "</text>",
                      fontFile)
            .placements();
      };
      EXPECT_THAT(place("mixed"), Pointwise(PlacedNear(kTolerance), place("sideways")));
    }
  }
}

/// Two characters in one span, or in two spans that differ in their paint.
struct PairCase {
  std::string_view first;
  std::string_view second;

  std::string content(bool split) const {
    return std::string(first) +
           (split ? "<tspan fill='red'>" + std::string(second) + "</tspan>" : std::string(second));
  }
};

/// Vertical text with \p content and \p style.
std::string VerticalText(std::string_view content, std::string_view style) {
  return "<text font-size='100' writing-mode='vertical-rl' style='" + std::string(style) + "'>" +
         std::string(content) + "</text>";
}

TEST_P(TextBaselineOrientationTest, PaintSpansKeepTheKerningOfRotatedQuotationMarks) {
  // The font has no `vert` alternate of the quotation marks. The distance of each pair is the
  // advance of its first glyph, 544 units for the letter and 427 for the marks, and its kerning.
  struct Case {
    PairCase pair;
    double units;
  };
  for (const Case& test : {Case{{"A", "&#x201D;"}, 544 - 56}, Case{{"&#x201D;", "A"}, 427 - 59},
                           Case{{"A", "&#x201C;"}, 544 - 67}, Case{{"&#x201C;", "A"}, 427 - 56}}) {
    for (const bool split : {false, true}) {
      SCOPED_TRACE(test.pair.content(split));
      const LaidOutText text = layout(VerticalText(test.pair.content(split), ""));
      ASSERT_THAT(text.rotations(), ElementsAre(90.0, 90.0));
      EXPECT_THAT(text.yPositions()[1] - text.yPositions()[0],
                  DoubleNear(test.units / 10, kTolerance));
    }
  }
}

TEST_P(TextBaselineOrientationTest, RotatedQuotationMarksBeforeHebrewAreKernedLikeSidewaysText) {
  // The Hebrew letter makes the engine resolve the text direction. U+201C has the glyph of `A`,
  // which the font kerns with U+201D on both sides.
  const std::vector<uint8_t> font = tests::WithSfntTable(
      ReadFont(kSourceSans), "cmap",
      CharacterMapTable(
          {{U' ', 1}, {U'A', 2}, {U'\u201C', 2}, {U'\u201D', 1271}, {U'\u05D0', 16}}));
  for (const PairCase& pair :
       {PairCase{"A", "&#x201D;"}, PairCase{"&#x201D;", "A"}, PairCase{"&#x201C;", "&#x201D;"},
        PairCase{"&#x201D;", "&#x201C;"}}) {
    // The first style has no lines. The width of the last one leaves a line of two characters only
    // if they are kerned, because their advances are 97.1 and their kerning is at least 5.6.
    for (const std::string_view lines : {"", "inline-size:700px;", "white-space:pre;",
                                         "inline-size:94px;overflow-wrap:anywhere;"}) {
      SCOPED_TRACE(lines);
      const auto place = [&](bool split, std::string_view style) {
        return layoutWithFont(
            VerticalText(pair.content(split) + "&#x5D0;", std::string(lines) + std::string(style)),
            font);
      };
      const LaidOutText expected = place(false, "text-orientation:sideways");
      const LaidOutText unkerned = place(false, "text-orientation:sideways;font-kerning:none");
      ASSERT_THAT(expected.yPositions(), SizeIs(3));
      ASSERT_THAT(unkerned.yPositions(), SizeIs(3));
      ASSERT_THAT(expected.placements(), Not(Pointwise(PlacedNear(5.0), unkerned.placements())));
      for (const bool split : {false, true}) {
        SCOPED_TRACE(pair.content(split));
        EXPECT_THAT(place(split, "").placements(),
                    Pointwise(PlacedNear(kTolerance), expected.placements()));
      }
    }
  }
}

TEST_P(TextBaselineOrientationTest, QuotationMarksBetweenHebrewLettersAreKernedLikeSidewaysText) {
  // The letter has the glyph of `A`, which the font kerns with U+201D on both sides. The simple
  // backend uses that kerning, but HarfBuzz positions Hebrew text only with a table for its script.
  std::vector<uint8_t> font =
      tests::WithSfntTable(ReadFont(kSourceSans), "cmap",
                           CharacterMapTable({{U' ', 1}, {U'\u05D0', 2}, {U'\u201D', 1271}}));
  if (GetParam() == Backend::Full) {
    font = tests::WithSfntTable(font, "GPOS",
                                RightToLeftKerningTable("hebr", {{2, 1271, -120}, {1271, 2, -80}}));
  }
  constexpr std::string_view kText = "&#x5D0;&#x201D;&#x5D0;";
  // The first style has no lines.
  for (const std::string_view lines : {"", "inline-size:700px;", "white-space:pre;"}) {
    SCOPED_TRACE(lines);
    const auto inkCenters = [&](std::string_view content, std::string_view style) {
      return layoutWithFont(VerticalText(content, std::string(lines) + std::string(style)), font)
          .inkCenters();
    };
    const std::vector<double> expected = inkCenters(kText, "text-orientation:sideways");
    const std::vector<double> unkerned =
        inkCenters(kText, "text-orientation:sideways;font-kerning:none");
    ASSERT_THAT(expected, SizeIs(3));
    ASSERT_THAT(unkerned, SizeIs(3));
    // The last character is on top, and each pair is closer together than without kerning.
    ASSERT_THAT(expected[1] - expected[2], testing::Lt(unkerned[1] - unkerned[2] - 5.0));
    ASSERT_THAT(expected[0] - expected[1], testing::Lt(unkerned[0] - unkerned[1] - 5.0));
    for (const std::string_view content :
         {kText, std::string_view("&#x5D0;<tspan fill='red'>&#x201D;</tspan>&#x5D0;"),
          std::string_view("&#x5D0;&#x201D;<tspan fill='red'>&#x5D0;</tspan>")}) {
      SCOPED_TRACE(content);
      EXPECT_THAT(inkCenters(content, ""), Pointwise(DoubleNear(kTolerance), expected));
    }
  }
}

TEST_P(TextBaselineOrientationTest, QuotationMarksAtTheEdgeOfHebrewTextAreLaidOutLikeSidewaysText) {
  // Such a mark has the left-to-right direction of the text, so it is not kerned with the letter.
  const std::vector<uint8_t> font =
      tests::WithSfntTable(ReadFont(kSourceSans), "cmap",
                           CharacterMapTable({{U' ', 1}, {U'\u05D0', 2}, {U'\u201D', 1271}}));
  for (const std::string_view content : {"&#x5D0;&#x201D;", "&#x201D;&#x5D0;"}) {
    SCOPED_TRACE(content);
    const auto place = [&](std::string_view style) {
      return layoutWithFont(VerticalText(content, style), font).placements();
    };
    const auto expected = place("text-orientation:sideways");
    ASSERT_THAT(expected, SizeIs(2));
    EXPECT_THAT(place(""), Pointwise(PlacedNear(kTolerance), expected));
  }
}

TEST_P(TextBaselineOrientationTest, SmallCapitalsAreNotKernedLikeTheirLowercaseLetters) {
  // The Hebrew letter makes the engine resolve the text direction. The lowercase letter has the
  // glyph of `A`, which the font kerns with U+201D. The capital has the glyph of `H`, which it does
  // not.
  const std::vector<uint8_t> font =
      GeneratedFont({{U' ', 1}, {U'a', 2}, {U'A', 9}, {U'\u201D', 1271}, {U'\u05D0', 16}},
                    {{"ccmp", {500}, 501}});
  for (const PairCase& pair : {PairCase{"a", "&#x201D;"}, PairCase{"&#x201D;", "a"}}) {
    const auto place = [&](bool split, std::string_view style) {
      return layoutWithFont(VerticalText(pair.content(split) + "&#x5D0;",
                                         "font-variant:small-caps;" + std::string(style)),
                            font)
          .placements();
    };
    const auto expected = place(false, "text-orientation:sideways");
    ASSERT_THAT(expected, SizeIs(3));
    for (const bool split : {false, true}) {
      SCOPED_TRACE(pair.content(split));
      EXPECT_THAT(place(split, ""), Pointwise(PlacedNear(kTolerance), expected));
    }
  }
}

TEST_P(TextBaselineOrientationTest, LettersBesideAnUprightCharacterKeepTheirKerning) {
  // U+00A9 and U+2122 are upright. U+2019 rotates, because the font has no `vert` alternate of it.
  for (const std::string_view mark : {"&#xA9;", "&#x2122;", "&#x2019;"}) {
    const auto letterDistance = [&](std::string_view content, std::string_view style) {
      const auto positions = layout(VerticalText(content, style)).yPositions();
      EXPECT_THAT(positions, SizeIs(3));
      return positions.size() == 3 ? positions[1] - positions[0] : 0.0;
    };
    const std::string joined = "AV" + std::string(mark);
    const std::string split = "AV<tspan fill='red'>" + std::string(mark) + "</tspan>";
    const double expected = letterDistance(joined, "text-orientation:sideways");
    ASSERT_THAT(expected, testing::Lt(letterDistance(joined, "font-kerning:none") - 1.0));
    for (const std::string& content : {joined, split}) {
      SCOPED_TRACE(content);
      EXPECT_THAT(letterDistance(content, ""), DoubleNear(expected, kTolerance));
    }
  }
}

TEST_P(TextBaselineOrientationTest, UprightAndRotatedCharactersAreNotKerned) {
  // U+00A9 is upright. It has the glyph of U+201D, which the font kerns with `A` on both sides.
  const std::vector<uint8_t> font = tests::WithSfntTable(
      ReadFont(kSourceSans), "cmap", CharacterMapTable({{U' ', 1}, {U'A', 2}, {U'\u00A9', 1271}}));
  for (const PairCase& pair : {PairCase{"A", "&#xA9;"}, PairCase{"&#xA9;", "A"}}) {
    const LaidOutText unkerned =
        layoutWithFont(VerticalText(pair.content(false), "font-kerning:none"), font);
    ASSERT_THAT(unkerned.rotations(), testing::UnorderedElementsAre(0.0, 90.0));
    for (const bool split : {false, true}) {
      SCOPED_TRACE(pair.content(split));
      EXPECT_THAT(layoutWithFont(VerticalText(pair.content(split), ""), font).placements(),
                  Pointwise(PlacedNear(kTolerance), unkerned.placements()));
    }
  }
}

TEST_P(TextBaselineOrientationTest, RightToLeftRunsReverseWhetherOrNotTheirBracketsRotate) {
  // U+202E overrides the direction of the text up to U+202C. Only the full backend has upright
  // brackets here. The second text has an upright character between them on both backends.
  for (const auto& [middle, middleName] :
       {std::pair{std::string_view("A"), std::string_view("A")},
        std::pair{std::string_view("&#x65E5;"), std::string_view("U+65E5")}}) {
    SCOPED_TRACE(middleName);
    const auto text = layout("<text font-size='20' writing-mode='vertical-rl'>&#x202E;&#x3008;" +
                                 std::string(middle) + "&#x3009;&#x202C;</text>",
                             kMplus);
    ASSERT_THAT(text.characterInk, SizeIs(3));
    std::vector<std::pair<double, std::string_view>> topToBottom;
    for (const std::string_view name :
         {std::string_view("U+3008"), middleName, std::string_view("U+3009")}) {
      const Box2d& ink = text.characterInk[topToBottom.size()];
      topToBottom.emplace_back((ink.topLeft.y + ink.bottomRight.y) / 2, name);
    }
    std::sort(topToBottom.begin(), topToBottom.end());
    EXPECT_THAT(topToBottom, ElementsAre(Pair(testing::_, "U+3009"), Pair(testing::_, middleName),
                                         Pair(testing::_, "U+3008")));
  }
}

TEST_P(TextBaselineOrientationTest, RightToLeftBracketsAreMirroredWithAMarkThatIsUprightByItself) {
  if (GetParam() == Backend::Full) {
    GTEST_SKIP() << "The full backend has upright brackets in this font";
  }
  // U+202E overrides the direction of the text up to U+202C.
  const auto layoutOriented = [&](std::string_view orientation) {
    return layout("<text font-size='20' writing-mode='vertical-rl' text-orientation='" +
                      std::string(orientation) +
                      "'>&#x202E;&#x3008;&#x3099;&#x3009;&#x202C;</text>",
                  kMplus);
  };
  const LaidOutText mixed = layoutOriented("mixed");
  const LaidOutText sideways = layoutOriented("sideways");
  EXPECT_THAT(mixed.glyphIndices(), testing::ElementsAreArray(sideways.glyphIndices()));
  EXPECT_THAT(mixed.placements(), Pointwise(PlacedNear(kTolerance), sideways.placements()));
}

/// Text content and attributes that `sideways-*` lays out like horizontal text.
struct SidewaysCase {
  std::string_view attributes;
  std::string_view content;
};

constexpr SidewaysCase kSidewaysCases[] = {
    {"", "AVAT"},
    {"text-orientation='upright'", "AVAT"},
    {"text-anchor='middle'", "AVAT"},
    {"text-anchor='end'", "AVAT"},
    {"letter-spacing='7'", "AVAT"},
    {"textLength='400'", "AVAT"},
    {"textLength='400' lengthAdjust='spacingAndGlyphs'", "AVAT"},
    {"dominant-baseline='hanging'", "AVAT"},
    {"dominant-baseline='central'", "AVAT"},
    {"", "A<tspan fill='red'>V</tspan>AT"},
    {"", "A<tspan font-size='50' baseline-shift='super'>V</tspan>T"},
    {"", "A<tspan font-size='50' baseline-shift='top'>V</tspan>T"},
    {"", "A<tspan font-size='50' baseline-shift='bottom'>V</tspan>T"},
};

/// Lays out horizontal text at the origin and maps every placement with \p map.
template <typename Map>
std::vector<Placement> MapPlacements(std::vector<Placement> placements, const Map& map) {
  for (Placement& placement : placements) {
    placement = map(placement);
  }
  return placements;
}

TEST_P(TextBaselineOrientationTest, SidewaysRlIsHorizontalTextTurnedClockwise) {
  const auto turn = [](const Placement& from) {
    return Placement{Vector2d(300 - from.origin.y, 200 + from.origin.x), from.degrees + 90};
  };
  for (const auto& [attributes, content] : kSidewaysCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    const auto sideways = layout("<text x='300' y='200' writing-mode='sideways-rl'" + rest);
    EXPECT_THAT(sideways.placements(),
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.placements(), turn)));
    EXPECT_THAT(sideways.characterEdges,
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.characterEdges, turn)));
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysLrIsHorizontalTextTurnedCounterclockwise) {
  const auto turn = [](const Placement& from) {
    return Placement{Vector2d(300 + from.origin.y, 200 - from.origin.x), from.degrees - 90};
  };
  for (const auto& [attributes, content] : kSidewaysCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    const auto sideways = layout("<text x='300' y='200' writing-mode='sideways-lr'" + rest);
    EXPECT_THAT(sideways.placements(),
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.placements(), turn)));
    EXPECT_THAT(sideways.characterEdges,
                Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.characterEdges, turn)));
  }
}

/// Text over several lines, or with a line start or a span boundary inside a word. Each line of
/// `sideways-*` text must have the glyphs, anchor and indent of the same line of horizontal text.
constexpr SidewaysCase kSidewaysLineCases[] = {
    {"style='inline-size:250px'", "AVAT To AV"},
    {"style='inline-size:250px' text-anchor='middle'", "AVAT To AV"},
    {"style='inline-size:250px' text-anchor='end'", "AVAT To AV"},
    {"style='inline-size:250px;line-height:150px'", "AVAT To AV"},
    {"style='inline-size:300px;text-indent:60px'", "AVAT To AV"},
    {"style='inline-size:300px;text-indent:60px' text-anchor='middle'", "AVAT To AV"},
    {"style='inline-size:300px;text-indent:60px' text-anchor='end'", "AVAT To AV"},
    {"style='inline-size:250px;text-indent:-60px' text-anchor='middle'", "AVAT To AV"},
    {"style='inline-size:300px;letter-spacing:7px;word-spacing:20px'", "AVAT To AV"},
    {"style='white-space:pre'", "AV&#10;To&#9;A&#10;AVAT"},
    {"style='white-space:pre' text-anchor='end'", "AV&#10;To&#9;A&#10;AVAT"},
    {"style='white-space:pre;inline-size:500px;text-indent:60px' text-anchor='middle'",
     "AV&#10;To&#9;A&#10;AVAT"},
    {"style='white-space:pre-wrap;inline-size:250px' text-anchor='middle'", "AV  To   AVAT"},
    {"style='white-space:break-spaces;inline-size:250px' text-anchor='end'", "AV  To   AVAT"},
    {"style='overflow-wrap:anywhere;inline-size:150px'", "AVATAVAT To"},
    {"style='overflow-wrap:anywhere;inline-size:150px;text-indent:40px' text-anchor='middle'",
     "AVATAVAT To"},
    {"style='overflow-wrap:anywhere;inline-size:150px'", "To AV<tspan>ATAV</tspan>AT"},
    {"style='inline-size:250px' text-anchor='middle'",
     "AV A<tspan fill='red'>V</tspan>AT <tspan font-size='50'>To</tspan> AV"},
    {"style='inline-size:250px'", "AV A<tspan style='text-orientation:upright'>V</tspan>AT To AV"},
    {"style='inline-size:250px'",
     "AVAT <tspan font-size='50' baseline-shift='top'>To</tspan> AVAT"},
    {"style='inline-size:250px' dominant-baseline='hanging'", "AVAT To AV"},
};

/// Spans and per-character attributes on one line that `sideways-*` lays out like horizontal text.
constexpr SidewaysCase kSidewaysSpanCases[] = {
    {"", "A<tspan style='text-orientation:upright'>V</tspan>AT"},
    {"style='text-orientation:upright'", "A<tspan style='text-orientation:mixed'>V</tspan>AT"},
    {"", "of<tspan fill='red'>f</tspan><tspan style='text-orientation:upright'>i</tspan>ce"},
    {"text-anchor='middle'", "A<tspan textLength='200'>VA</tspan>T"},
    {"", "A<tspan textLength='200' lengthAdjust='spacingAndGlyphs'>VA</tspan>T"},
    {"rotate='30'", "AVA"},
};

/// A `sideways-*` mode and how it turns horizontal text about the origin.
struct SidewaysTurn {
  std::string_view mode;
  double clockwise;  //!< 1 for a clockwise quarter turn, -1 for a counterclockwise one.

  /// Where \p from ends up in text at (300, 200).
  Placement operator()(const Placement& from) const {
    return {Vector2d(300 - clockwise * from.origin.y, 200 + clockwise * from.origin.x),
            from.degrees + clockwise * 90};
  }
};

constexpr SidewaysTurn kSidewaysTurns[] = {{"sideways-rl", 1}, {"sideways-lr", -1}};

/// Expects \p sideways to have the glyphs and character edges of \p horizontal, turned.
void ExpectTurned(const LaidOutText& sideways, const LaidOutText& horizontal,
                  const SidewaysTurn& turn) {
  EXPECT_THAT(sideways.glyphIndices(), testing::ElementsAreArray(horizontal.glyphIndices()));
  EXPECT_THAT(sideways.placements(),
              Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.placements(), turn)));
  EXPECT_THAT(sideways.characterEdges,
              Pointwise(PlacedNear(kTolerance), MapPlacements(horizontal.characterEdges, turn)));
}

TEST_P(TextBaselineOrientationTest, SidewaysLinesAreHorizontalLinesTurned) {
  for (const auto& [attributes, content] : kSidewaysLineCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    // The case covers more than one line.
    ASSERT_THAT(horizontal.yPositions(), testing::Contains(testing::Gt(100.0)));
    for (const SidewaysTurn& turn : kSidewaysTurns) {
      SCOPED_TRACE(turn.mode);
      ExpectTurned(
          layout("<text x='300' y='200' writing-mode='" + std::string(turn.mode) + "'" + rest),
          horizontal, turn);
    }
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysSpansAreHorizontalSpansTurned) {
  for (const auto& [attributes, content] : kSidewaysSpanCases) {
    SCOPED_TRACE(std::string(attributes) + " " + std::string(content));
    const std::string rest =
        " font-size='100' " + std::string(attributes) + ">" + std::string(content) + "</text>";
    const auto horizontal = layout("<text" + rest);
    for (const SidewaysTurn& turn : kSidewaysTurns) {
      SCOPED_TRACE(turn.mode);
      ExpectTurned(
          layout("<text x='300' y='200' writing-mode='" + std::string(turn.mode) + "'" + rest),
          horizontal, turn);
    }
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysLinesTurnAuthoredPositionsAndOffsets) {
  // Position attributes keep the document's axes, so each mode needs its own values to reach the
  // turned position. Only text without `inline-size` uses them.
  struct Case {
    std::string_view horizontal;
    std::string_view sidewaysRl;
    std::string_view sidewaysLr;
  };
  for (const Case& c : {Case{"dx='20' dy='30'", "dx='-30' dy='20'", "dx='30' dy='-20'"},
                        Case{"x='40'", "y='240'", "y='160'"}, Case{"y='250'", "x='50'", "x='550'"},
                        Case{"x='40' y='250'", "x='50' y='240'", "x='550' y='160'"}}) {
    for (const std::string_view anchor : {"start", "middle", "end"}) {
      SCOPED_TRACE(std::string(c.horizontal) + " " + std::string(anchor));
      const auto place = [&](std::string_view attributes, std::string_view position) {
        return layout("<text " + std::string(attributes) +
                      " font-size='100' style='white-space:pre' text-anchor='" +
                      std::string(anchor) + "'>AV <tspan " + std::string(position) +
                      ">AT</tspan>&#10;To AV</text>");
      };
      const auto horizontal = place("", c.horizontal);
      ASSERT_THAT(horizontal.yPositions(), testing::Contains(testing::Gt(100.0)));
      for (const SidewaysTurn& turn : kSidewaysTurns) {
        SCOPED_TRACE(turn.mode);
        ExpectTurned(place("x='300' y='200' writing-mode='" + std::string(turn.mode) + "'",
                           turn.clockwise > 0 ? c.sidewaysRl : c.sidewaysLr),
                     horizontal, turn);
      }
    }
  }
}

TEST_P(TextBaselineOrientationTest, SidewaysTextKeepsAuthoredPositions) {
  const auto place = [&](std::string_view mode) {
    return layout("<text font-size='100' x='30 60' y='300 250' writing-mode='" + std::string(mode) +
                  "'>AV</text>")
        .placements();
  };
  EXPECT_THAT(place("sideways-rl"),
              Pointwise(PlacedNear(kTolerance),
                        std::vector<Placement>{{Vector2d(30, 300), 90}, {Vector2d(60, 250), 90}}));
  EXPECT_THAT(place("sideways-lr"),
              Pointwise(PlacedNear(kTolerance), std::vector<Placement>{{Vector2d(30, 300), -90},
                                                                       {Vector2d(60, 250), -90}}));
}

TEST_P(TextBaselineOrientationTest, SidewaysOffsetsMoveAlongDocumentAxes) {
  for (const std::string_view mode : {"sideways-rl", "sideways-lr"}) {
    SCOPED_TRACE(mode);
    const auto place = [&](std::string_view offsets) {
      return layout("<text font-size='100' x='30' y='300' writing-mode='" + std::string(mode) +
                    "'>A<tspan " + std::string(offsets) + ">V</tspan></text>")
          .placements();
    };
    const auto moved = MapPlacements(place("dx='0' dy='0'"), [](Placement from) {
      if (from.origin.y != 300) {
        from.origin += Vector2d(5, 11);
      }
      return from;
    });
    ASSERT_THAT(moved, SizeIs(2));
    EXPECT_THAT(std::abs(moved.front().degrees), DoubleNear(90.0, 1e-6));
    EXPECT_THAT(place("dx='5' dy='11'"), Pointwise(PlacedNear(kTolerance), moved));
  }
}

/// Fonts whose substitutions the test chooses. Only the full backend applies substitutions.
class TextSubstitutionTest : public TextBaselineOrientationTest {};

INSTANTIATE_TEST_SUITE_P(FullBackend, TextSubstitutionTest, testing::Values(Backend::Full),
                         [](const auto&) { return "Full"; });

TEST_P(TextSubstitutionTest, OnlyVerticalAlternatesKeepTransformedCharactersUpright) {
  const auto place = [&](const std::vector<Substitution>& substitutions) {
    return layoutWithFont("<text font-size='20' writing-mode='vertical-rl'>&#x201C;</text>",
                          GeneratedFont({{U' ', 1}, {U'\u201C', 2}}, substitutions));
  };
  // Composition replaces the glyph in every direction, so it does not make the glyph upright.
  const auto composed = place({{"ccmp", {2}, 3}});
  EXPECT_THAT(composed.glyphIndices(), ElementsAre(3));
  EXPECT_THAT(composed.rotations(), ElementsAre(90.0));

  const auto vertical = place({{"ccmp", {2}, 3}, {"vert", {3}, 4}});
  EXPECT_THAT(vertical.glyphIndices(), ElementsAre(4));
  EXPECT_THAT(vertical.rotations(), ElementsAre(0.0));
}

TEST_P(TextSubstitutionTest, VerticalAlternatesAreNotKernedWithRotatedCharacters) {
  // The font kerns U+201D with `A` on both sides, but its `vert` alternate of U+201D is upright.
  const std::vector<uint8_t> font =
      GeneratedFont({{U' ', 1}, {U'A', 2}, {U'\u201D', 1271}}, {{"vert", {1271}, 1270}});
  for (const PairCase& pair : {PairCase{"A", "&#x201D;"}, PairCase{"&#x201D;", "A"}}) {
    const LaidOutText unkerned =
        layoutWithFont(VerticalText(pair.content(false), "font-kerning:none"), font);
    ASSERT_THAT(unkerned.rotations(), testing::UnorderedElementsAre(0.0, 90.0));
    for (const bool split : {false, true}) {
      SCOPED_TRACE(pair.content(split));
      EXPECT_THAT(layoutWithFont(VerticalText(pair.content(split), ""), font).placements(),
                  Pointwise(PlacedNear(kTolerance), unkerned.placements()));
    }
  }
}

TEST_P(TextSubstitutionTest, LettersBesideAnUprightCharacterKeepTheirKerningAndLigatures) {
  // U+00A9 is upright, and so is the `vert` alternate of the apostrophe, U+2019. The font kerns
  // U+0041 U+0056 and forms a ligature of U+0066 U+0069.
  const std::vector<uint8_t> font =
      GeneratedFont({{U' ', 1},
                     {U'A', 2},
                     {U'V', 23},
                     {U'f', 100},
                     {U'i', 101},
                     {U'\u00A9', 1337},
                     {U'\u2019', 1271}},
                    {{"liga", {100, 101}, 102}, {"vert", {1271}, 1270}});
  for (const std::string_view mark : {"&#xA9;", "&#x2019;"}) {
    const auto place = [&](std::string_view letters, bool split, std::string_view style) {
      const std::string content = PairCase{letters, mark}.content(split);
      return layoutWithFont(VerticalText(content, style), font);
    };
    const auto sideways = place("AV", false, "text-orientation:sideways").yPositions();
    const auto unkerned = place("AV", false, "font-kerning:none").yPositions();
    ASSERT_THAT(sideways, SizeIs(3));
    ASSERT_THAT(unkerned, SizeIs(3));
    ASSERT_THAT(sideways[1], testing::Lt(unkerned[1] - 1.0));
    for (const bool split : {false, true}) {
      SCOPED_TRACE(std::string(mark) + (split ? " in its own span" : ""));
      const LaidOutText kerned = place("AV", split, "");
      ASSERT_THAT(kerned.rotations(), ElementsAre(90.0, 90.0, 0.0));
      EXPECT_THAT(kerned.yPositions()[1], DoubleNear(sideways[1], kTolerance));
      const LaidOutText ligature = place("fi", split, "");
      ASSERT_THAT(ligature.glyphs, SizeIs(2));
      EXPECT_THAT(ligature.glyphIndices().front(), testing::Eq(102));
    }
  }
}

TEST_P(TextSubstitutionTest, LigaturesAreNotKernedLikeTheirFirstCharacter) {
  // The Hebrew letter makes the engine resolve the text direction. U+0066 has the glyph of `A`,
  // which the font kerns with U+201D. The ligature has the glyph of `H`, which it does not.
  const std::vector<uint8_t> font =
      GeneratedFont({{U' ', 1}, {U'f', 2}, {U'i', 100}, {U'\u201D', 1271}, {U'\u05D0', 16}},
                    {{"liga", {2, 100}, 9}});
  const auto place = [&](bool split, std::string_view style) {
    return layoutWithFont(
        VerticalText(PairCase{"fi", "&#x201D;"}.content(split) + "&#x5D0;", style), font);
  };
  const LaidOutText expected = place(false, "text-orientation:sideways");
  ASSERT_THAT(expected.glyphIndices(), ElementsAre(9, 1271, 16));
  for (const bool split : {false, true}) {
    SCOPED_TRACE(split);
    EXPECT_THAT(place(split, "").placements(),
                Pointwise(PlacedNear(kTolerance), expected.placements()));
  }
}

/// A font with two Arabic letters, a vowel mark and U+201D that kerns \p pairs. U+0633 has the
/// glyph 21 at the start of a word. U+0645 has the glyph 22 inside a word and 23 at its end.
std::vector<uint8_t> ArabicFont(const std::vector<RightToLeftKerning>& pairs) {
  return tests::WithSfntTable(
      GeneratedFont(
          {{U' ', 1}, {U'\u0633', 2}, {U'\u0645', 16}, {U'\u064E', 2051}, {U'\u201D', 1271}},
          {{"fina", {16}, 23}, {"init", {2}, 21}, {"medi", {16}, 22}}),
      "GPOS", RightToLeftKerningTable("DFLT", pairs));
}

TEST_P(TextSubstitutionTest, QuotationMarksBetweenArabicWordsAreKernedWithJoinedLetters) {
  // Only the joined forms are kerned with U+201D: the end of the first word and the start of the
  // second one.
  const std::vector<uint8_t> font = ArabicFont({{23, 1271, -120}, {1271, 21, -80}});
  // The first style has no lines.
  for (const std::string_view lines : {"", "inline-size:700px;", "white-space:pre;"}) {
    SCOPED_TRACE(lines);
    const auto place = [&](bool split, std::string_view style) {
      const std::string mark = split ? "<tspan fill='red'>&#x201D;</tspan>" : "&#x201D;";
      return layoutWithFont(VerticalText("&#x633;&#x645;" + mark + "&#x633;&#x645;",
                                         std::string(lines) + std::string(style)),
                            font);
    };
    const LaidOutText expected = place(false, "text-orientation:sideways");
    ASSERT_THAT(expected.glyphIndices(), testing::UnorderedElementsAre(21, 23, 1271, 21, 23));
    const std::vector<double> centers = expected.inkCenters();
    const std::vector<double> unkerned =
        place(false, "text-orientation:sideways;font-kerning:none").inkCenters();
    ASSERT_THAT(centers, SizeIs(5));
    ASSERT_THAT(unkerned, SizeIs(5));
    ASSERT_THAT(centers[1] - centers[2], testing::Lt(unkerned[1] - unkerned[2] - 5.0));
    ASSERT_THAT(centers[2] - centers[3], testing::Lt(unkerned[2] - unkerned[3] - 5.0));
    for (const bool split : {false, true}) {
      SCOPED_TRACE(split);
      EXPECT_THAT(place(split, "").inkCenters(), Pointwise(DoubleNear(kTolerance), centers));
    }
  }
}

TEST_P(TextSubstitutionTest, VowelMarksDoNotChangeTheLettersKernedWithAQuotationMark) {
  // A vowel mark is between the two letters of each word, which join across it.
  const std::vector<uint8_t> font = ArabicFont({{23, 1271, -120}, {1271, 21, -80}});
  const auto inkCenters = [&](std::string_view style) {
    return layoutWithFont(VerticalText("&#x633;&#x64E;&#x645;&#x201D;&#x633;&#x64E;&#x645;", style),
                          font)
        .inkCenters();
  };
  const std::vector<double> expected = inkCenters("text-orientation:sideways");
  const std::vector<double> unkerned = inkCenters("text-orientation:sideways;font-kerning:none");
  ASSERT_THAT(expected, SizeIs(7));
  ASSERT_THAT(unkerned, SizeIs(7));
  ASSERT_THAT(expected[2] - expected[3], testing::Lt(unkerned[2] - unkerned[3] - 5.0));
  ASSERT_THAT(expected[3] - expected[4], testing::Lt(unkerned[3] - unkerned[4] - 5.0));
  EXPECT_THAT(inkCenters(""), Pointwise(DoubleNear(kTolerance), expected));
}

TEST_P(TextSubstitutionTest, SpansOfArabicLettersAreNotKernedLikeOtherFormsOfTheLetters) {
  // The font kerns a word of two letters. With a third letter, the second one has another glyph,
  // which the font does not kern.
  const std::vector<uint8_t> font = ArabicFont({{21, 23, -120}});
  for (const std::string_view writingMode : {"horizontal-tb", "vertical-rl"}) {
    SCOPED_TRACE(writingMode);
    const auto place = [&](std::string_view content, std::string_view style) {
      return layoutWithFont(
          "<text x='400' font-size='100' style='writing-mode:" + std::string(writingMode) + ";" +
              std::string(style) + "'>" + std::string(content) + "</text>",
          font);
    };
    const auto inkDistance = [](const LaidOutText& text) {
      EXPECT_THAT(text.characterInk, testing::Not(testing::IsEmpty()));
      return text.characterInk.empty()
                 ? 0.0
                 : (text.characterInk.front().topLeft - text.characterInk.back().topLeft).length();
    };
    constexpr std::string_view kWord = "&#x633;&#x645;";
    ASSERT_THAT(inkDistance(place(kWord, "")),
                testing::Lt(inkDistance(place(kWord, "font-kerning:none")) - 5.0));

    const LaidOutText joined = place("&#x633;&#x645;&#x633;", "");
    const LaidOutText split = place("&#x633;<tspan fill='red'>&#x645;</tspan>&#x633;", "");
    ASSERT_THAT(joined.glyphIndices(), testing::UnorderedElementsAre(21, 22, 2));
    EXPECT_THAT(split.glyphIndices(), testing::UnorderedElementsAre(21, 22, 2));
    EXPECT_THAT(split.placements(),
                testing::UnorderedPointwise(PlacedNear(kTolerance), joined.placements()));
  }
}

/// Glyphs of \ref LigatureFont. Glyphs up to 10 are single characters, the others are ligatures.
enum LigatureGlyph : uint16_t {
  kF = 2,
  kI = 3,
  kOne = 4,
  kKeycapMark = 5,
  kFlag = 6,
  kTagG = 7,
  kTagEnd = 8,
  kSeen = 9,
  kMeem = 10,
  kFi = 20,
  kKeycap = 21,
  kTagFlag = 22,
  kSeenMeem = 23,
};

/// A font that forms every ligature with `liga`.
std::vector<uint8_t> LigatureFont() {
  return GeneratedFont({{U' ', 1},
                        {U'1', kOne},
                        {U'f', kF},
                        {U'i', kI},
                        {U'\u0633', kSeen},
                        {U'\u0645', kMeem},
                        {U'\u20E3', kKeycapMark},
                        {U'\U0001F3F4', kFlag},
                        {U'\U000E0067', kTagG},
                        {U'\U000E007F', kTagEnd}},
                       {{"liga", {kF, kI}, kFi},
                        {"liga", {kOne, kKeycapMark}, kKeycap},
                        {"liga", {kFlag, kTagG, kTagEnd}, kTagFlag},
                        {"liga", {kSeen, kMeem}, kSeenMeem}});
}

TEST_P(TextSubstitutionTest, SpansOfDifferentFillAreShapedApart) {
  const auto glyphs = [&](std::string_view attributes) {
    return layoutWithFont(
               "<text font-size='20'>f<tspan " + std::string(attributes) + ">i</tspan></text>",
               LigatureFont())
        .glyphIndices();
  };
  EXPECT_THAT(glyphs(""), ElementsAre(kFi));
  EXPECT_THAT(glyphs("fill='red'"), ElementsAre(kF, kI));
}

TEST_P(TextSubstitutionTest, SpacingDisablesLigaturesOnlyBetweenSpacedCharacters) {
  const auto glyphs = [&](std::string_view attributes, std::string_view content) {
    return layoutWithFont("<text font-size='20' " + std::string(attributes) + ">" +
                              std::string(content) + "</text>",
                          LigatureFont())
        .glyphIndices();
  };
  // A keycap, U+0031 U+20E3, between letters.
  constexpr std::string_view kKeycapText = "fi1&#x20E3;fi";
  EXPECT_THAT(glyphs("", kKeycapText), ElementsAre(kFi, kKeycap, kFi));
  EXPECT_THAT(glyphs("letter-spacing='2'", kKeycapText), ElementsAre(kF, kI, kKeycap, kF, kI));

  // A flag of tag characters after letters.
  constexpr std::string_view kTagFlagText = "fi&#x1F3F4;&#xE0067;&#xE007F;";
  EXPECT_THAT(glyphs("", kTagFlagText), ElementsAre(kFi, kTagFlag));
  EXPECT_THAT(glyphs("letter-spacing='2'", kTagFlagText), ElementsAre(kF, kI, kTagFlag));

  // Arabic letters get no spacing.
  constexpr std::string_view kArabicText = "&#x633;&#x645;";
  EXPECT_THAT(glyphs("", kArabicText), ElementsAre(kSeenMeem));
  EXPECT_THAT(glyphs("letter-spacing='2'", kArabicText), ElementsAre(kSeenMeem));
}

TEST_P(TextSubstitutionTest, WrappingBetweenLettersKeepsLigaturesOfSpacedReorderedText) {
  // Two Arabic letters, then two keycaps, in an area too narrow for any of them.
  const auto text = layoutWithFont(
      "<text font-size='20' letter-spacing='2' style='inline-size:1px;overflow-wrap:anywhere'>"
      "&#x633;&#x645;1&#x20E3;1&#x20E3;</text>",
      LigatureFont());
  EXPECT_THAT(text.glyphIndices(), ElementsAre(kSeenMeem, kKeycap, kKeycap));
  const std::vector<double> y = text.yPositions();
  ASSERT_THAT(y, SizeIs(3));
  EXPECT_THAT(y[1], testing::Gt(y[0] + 10.0));
  EXPECT_THAT(y[2], testing::Gt(y[1] + 10.0));
}

TEST_P(TextSubstitutionTest, SpacingKeepsEveryEmojiOfLongTextWhole) {
  constexpr size_t kKeycaps = 200;
  std::string content;
  for (size_t i = 0; i < kKeycaps; ++i) {
    content += "f1&#x20E3;";
  }
  EXPECT_THAT(layoutWithFont("<text font-size='20' letter-spacing='2'>" + content + "</text>",
                             LigatureFont())
                  .glyphIndices(),
              testing::Contains(int{kKeycap}).Times(static_cast<int>(kKeycaps)));
}

TEST_P(TextSubstitutionTest, SpacesOfCursiveTextDoNotUseUpTheSpacedRanges) {
  Registry registry;
  FontManager fonts(registry);
  const FontHandle font = fonts.loadFontData(LigatureFont(), FontDataTrust::Trusted);
  ASSERT_THAT(static_cast<bool>(font), testing::IsTrue());
  const TextBackendFull backend(fonts, registry);

  // Words of U+0633, then Latin letters.
  std::string text;
  for (int i = 0; i < 100; ++i) {
    text += "\xD8\xB3 ";
  }
  text += "fi";
  TextBackend::ShapingContext context{0, text.size()};
  context.suppressOptionalLigatures = true;
  const TextBackend::ShapedRun run =
      backend.shapeRunInContext(font, 20.0f, text, context, 0, text.size(), false,
                                TextOrientation::Mixed, FontVariant::Normal, true);
  std::vector<int> glyphs;
  for (const auto& glyph : run.glyphs) {
    glyphs.push_back(glyph.glyphIndex);
  }
  EXPECT_THAT(glyphs, AllOf(Contains(int{kF}), Contains(int{kI}), Not(Contains(int{kFi}))));
}

TEST_P(TextSubstitutionTest, SpacingKeepsLigaturesAfterTheLimitOfSpacedRanges) {
  // Each `fi` is one range, which ends at the keycap after it. The limit is 64 ranges.
  std::string content;
  std::vector<int> expected;
  for (int i = 0; i < 70; ++i) {
    content += "fi1&#x20E3;";
    if (i < 64) {
      expected.insert(expected.end(), {kF, kI, kKeycap});
    } else {
      expected.insert(expected.end(), {kFi, kKeycap});
    }
  }
  EXPECT_THAT(layoutWithFont("<text font-size='20' letter-spacing='2'>" + content + "</text>",
                             LigatureFont())
                  .glyphIndices(),
              testing::ElementsAreArray(expected));
}

/// Glyph, cluster, advances and offsets of a shaped glyph.
using ShapedRecord = std::tuple<int, uint32_t, double, double, double, double>;

std::vector<ShapedRecord> Records(const TextBackend::ShapedRun& run) {
  std::vector<ShapedRecord> result;
  for (const auto& glyph : run.glyphs) {
    result.emplace_back(glyph.glyphIndex, glyph.cluster, glyph.xAdvance, glyph.yAdvance,
                        glyph.xOffset, glyph.yOffset);
  }
  return result;
}

/// Mixed vertical text shaped by the full backend. The engine turns the horizontal advances and
/// offsets of rotated glyphs, so they must be those of horizontal text.
class RotatedShapingTest : public testing::Test {
protected:
  static constexpr float kFontSize = 1000.0f;

  FontHandle load(std::string_view fontFile) {
    const FontHandle font = fonts_.loadFontData(ReadFont(fontFile), FontDataTrust::Trusted);
    EXPECT_THAT(static_cast<bool>(font), testing::IsTrue()) << fontFile;
    return font;
  }

  TextBackend::ShapedRun shape(FontHandle font, std::string_view text, bool vertical) const {
    return backend_.shapeRun(font, kFontSize, text, 0, text.size(), vertical,
                             TextOrientation::Mixed, FontVariant::Normal, false);
  }

  Registry registry_;
  FontManager fonts_{registry_};
  TextBackendFull backend_{fonts_, registry_};
};

TEST_F(RotatedShapingTest, MarksOfRotatedQuotationMarksKeepTheirPlacement) {
  const FontHandle font = load(kNotoMono);
  for (const std::string_view text : {"\xE2\x80\x9C\xCC\x81", "\xE2\x80\x9C\xCC\x81\xCC\x81"}) {
    SCOPED_TRACE(text);
    const auto horizontal = shape(font, text, false);
    ASSERT_THAT(
        horizontal.glyphs,
        Contains(AllOf(
            testing::Field("xAdvance", &TextBackend::ShapedGlyph::xAdvance, testing::DoubleEq(0)),
            testing::Field("xOffset", &TextBackend::ShapedGlyph::xOffset, testing::Lt(0)))));
    EXPECT_THAT(Records(shape(font, text, true)), testing::ElementsAreArray(Records(horizontal)));
  }
}

TEST_F(RotatedShapingTest, RotatedQuotationMarksKeepTheShapingOfTheLettersAroundThem) {
  // The accent after `x` has an offset, the font kerns `AVA`, and it has a ligature of `ff`.
  const FontHandle font = load(kSourceSans);
  for (const std::string_view text : {"\xE2\x80\x9Cx\xCC\x81\xE2\x80\x9D",
                                      "\xE2\x80\x9C"
                                      "AVA\xE2\x80\x9D",
                                      "\xE2\x80\x9Coff\xE2\x80\x9D"}) {
    SCOPED_TRACE(text);
    EXPECT_THAT(Records(shape(font, text, true)),
                testing::ElementsAreArray(Records(shape(font, text, false))));
  }
}

TEST_F(RotatedShapingTest, MarksOfRotatedLettersNextToUprightCharactersKeepTheirPlacement) {
  // U+00A9 is upright. The letter and its accent after it are not.
  const FontHandle font = load(kSourceSans);
  constexpr std::string_view kText = "\xC2\xA9x\xCC\x81";
  auto expected = Records(shape(font, kText.substr(2), false));
  ASSERT_THAT(expected, SizeIs(2));
  for (ShapedRecord& record : expected) {
    std::get<1>(record) += 2;
  }
  auto actual = Records(shape(font, kText, true));
  ASSERT_THAT(actual, SizeIs(3));
  EXPECT_THAT(std::get<3>(actual.front()), testing::Gt(0.0)) << "U+00A9 advances vertically";
  actual.erase(actual.begin());
  EXPECT_THAT(actual, testing::ElementsAreArray(expected));
}

TEST_F(RotatedShapingTest, LettersBesideAnIdeographAreNotKerned) {
  // The font kerns U+004A U+0061. U+65E5 is upright.
  const FontHandle font = load(kMplus);
  const auto kerned = shape(font, "Ja", false);
  const auto unkerned = backend_.shapeRunNoKerning(
      font, kFontSize, "Ja", 0, 2, false, TextOrientation::Mixed, FontVariant::Normal, false);
  const auto besideIdeograph = shape(font, "\xE6\x97\xA5Ja", true);
  ASSERT_THAT(kerned.glyphs, SizeIs(2));
  ASSERT_THAT(unkerned.glyphs, SizeIs(2));
  ASSERT_THAT(besideIdeograph.glyphs, SizeIs(3));
  ASSERT_THAT(kerned.glyphs[0].xAdvance, testing::Lt(unkerned.glyphs[0].xAdvance - 5.0));
  EXPECT_THAT(besideIdeograph.glyphs[1].xAdvance,
              DoubleNear(unkerned.glyphs[0].xAdvance, kTolerance));
}

TEST_F(RotatedShapingTest, RightToLeftRotatedClustersKeepTheOrderOfHorizontalText) {
  const FontHandle font = load(kNotoMono);
  constexpr std::string_view kText = "\xE2\x80\x9C\xCC\x81\xE2\x80\x9D";
  TextBackend::ShapingContext context{0, kText.size()};
  context.rightToLeft = true;
  const auto shapeInContext = [&](bool vertical) {
    context.detected = {};
    return backend_.shapeRunInContext(font, kFontSize, kText, context, 0, kText.size(), vertical,
                                      TextOrientation::Mixed, FontVariant::Normal, true);
  };
  const auto horizontal = shapeInContext(false);
  ASSERT_THAT(horizontal.glyphs, SizeIs(3));
  ASSERT_THAT(horizontal.glyphs.front().cluster, testing::Gt(horizontal.glyphs.back().cluster));
  ASSERT_THAT(horizontal.backward, testing::Optional(true));
  const auto rotated = shapeInContext(true);
  EXPECT_THAT(Records(rotated), testing::ElementsAreArray(Records(horizontal)));
  EXPECT_THAT(rotated.backward, testing::Optional(true));
}

TEST_F(RotatedShapingTest, RotatedClustersAreChargedOnceMore) {
  const auto callsFor = [&](std::string_view fontFile, std::string_view text) {
    TextBackend::ShapingContext::WorkBudget work{4096, 16};
    TextBackend::ShapingContext context{0, text.size()};
    context.work = &work;
    const auto run =
        backend_.shapeRunInContext(load(fontFile), kFontSize, text, context, 0, text.size(), true,
                                   TextOrientation::Mixed, FontVariant::Normal, true);
    EXPECT_THAT(run.glyphs, Not(testing::IsEmpty()));
    EXPECT_THAT(work.rejected, testing::IsFalse());
    return 16 - work.calls;
  };
  // Adjacent rotated clusters share one call. M PLUS 1p has a `vert` alternate of U+201C.
  EXPECT_THAT(callsFor(kSourceSans, "\xE2\x80\x9C\xCC\x81\xE2\x80\x9C\xCC\x81"), testing::Eq(2u));
  EXPECT_THAT(callsFor(kSourceSans, "\xE2\x80\x9C\xC2\xA9\xE2\x80\x9C"), testing::Eq(3u));
  EXPECT_THAT(callsFor(kMplus, "\xE2\x80\x9C"), testing::Eq(1u));
}

TEST_F(RotatedShapingTest, RejectedRepeatedShapingReturnsNoPartialRun) {
  // U+00A9 is upright, so only the quotation mark after it is shaped again.
  constexpr std::string_view kText = "\xC2\xA9\xE2\x80\x9C";
  const auto shapeWithCalls = [&](size_t calls) {
    TextBackend::ShapingContext::WorkBudget work{4096, calls};
    TextBackend::ShapingContext context{0, kText.size()};
    context.work = &work;
    const auto run =
        backend_.shapeRunInContext(load(kNotoMono), kFontSize, kText, context, 0, kText.size(),
                                   true, TextOrientation::Mixed, FontVariant::Normal, true);
    return std::pair(run.glyphs.size(), work.rejected);
  };
  EXPECT_THAT(shapeWithCalls(2), Pair(2u, false));
  EXPECT_THAT(shapeWithCalls(1), Pair(0u, true));
}

/// Arabic in vertical text. Only the full backend joins its letters.
class RotatedArabicTest : public TextBaselineOrientationTest {};

INSTANTIATE_TEST_SUITE_P(FullBackend, RotatedArabicTest, testing::Values(Backend::Full),
                         [](const auto&) { return "Full"; });

TEST_P(RotatedArabicTest, QuotedTextIsLaidOutLikeSidewaysText) {
  // The font has no `vert` alternate of the quotation marks, so every character rotates.
  struct Case {
    std::string_view attributes;
    std::string_view content;
  };
  constexpr std::string_view kQuoted = "&#x201C;&#x633;&#x644;&#x627;&#x645;&#x201D;";
  for (const Case& test :
       {Case{"", kQuoted}, Case{"textLength='300'", kQuoted},
        Case{"style='inline-size:700px'", kQuoted},
        Case{"style='white-space:pre'", "&#x201C;&#x633;&#x644;&#x627;&#x645;&#x201D;&#10;"},
        Case{"style='white-space:pre'", "&#9;&#x201C;&#x633;&#x644;&#x627;&#x645;&#x201D;"}}) {
    SCOPED_TRACE(std::string(test.attributes) + " " + std::string(test.content));
    const auto layoutAs = [&](std::string_view orientation) {
      return layout("<text font-size='40' writing-mode='vertical-rl' text-orientation='" +
                        std::string(orientation) + "' " + std::string(test.attributes) + ">" +
                        std::string(test.content) + "</text>",
                    kAmiri);
    };
    const LaidOutText expected = layoutAs("sideways");
    ASSERT_THAT(expected.glyphs, SizeIs(testing::Ge(6u)));
    const LaidOutText actual = layoutAs("mixed");
    EXPECT_THAT(actual.glyphIndices(), testing::ElementsAreArray(expected.glyphIndices()));
    EXPECT_THAT(actual.placements(), Pointwise(PlacedNear(kTolerance), expected.placements()));
  }
}

TEST_P(RotatedArabicTest, LettersAfterAnUprightCharacterReadFromRightToLeft) {
  // U+00A9 is upright. The bottom of the rotated word is its right end, where it starts.
  for (const std::string_view attributes :
       {"", "textLength='300'", "style='inline-size:700px'", "style='white-space:pre'"}) {
    SCOPED_TRACE(attributes);
    const std::string_view end = attributes == "style='white-space:pre'" ? "&#10;" : "";
    const LaidOutText text =
        layout("<text font-size='40' writing-mode='vertical-rl' " + std::string(attributes) +
                   ">&#xA9;&#x633;&#x644;&#x627;&#x645;" + std::string(end) + "</text>",
               kAmiri);
    ASSERT_THAT(text.characterInk, SizeIs(testing::Ge(5u)));
    std::vector<std::pair<double, std::string_view>> topToBottom;
    for (const std::string_view name :
         {"copyright", "first letter", "second letter", "third letter", "fourth letter"}) {
      const Box2d& ink = text.characterInk[topToBottom.size()];
      topToBottom.emplace_back((ink.topLeft.y + ink.bottomRight.y) / 2, name);
    }
    std::sort(topToBottom.begin(), topToBottom.end());
    EXPECT_THAT(topToBottom,
                ElementsAre(Pair(testing::_, "copyright"), Pair(testing::_, "fourth letter"),
                            Pair(testing::_, "third letter"), Pair(testing::_, "second letter"),
                            Pair(testing::_, "first letter")));
  }
}

TEST_P(RotatedArabicTest, WordsAroundAnUprightCharacterReadFromRightToLeft) {
  // U+00A9 is neutral, so it belongs to the right-to-left text, which starts at the bottom.
  for (const std::string_view attributes :
       {"", "textLength='300'", "style='inline-size:700px'", "style='white-space:pre'"}) {
    SCOPED_TRACE(attributes);
    const std::string_view end = attributes == "style='white-space:pre'" ? "&#10;" : "";
    const LaidOutText text =
        layout("<text font-size='40' writing-mode='vertical-rl' " + std::string(attributes) +
                   ">&#x633;&#x644;&#xA9;&#x645;&#x646;" + std::string(end) + "</text>",
               kAmiri);
    ASSERT_THAT(text.characterInk, SizeIs(testing::Ge(5u)));
    std::vector<std::pair<double, std::string_view>> topToBottom;
    for (const std::string_view name :
         {"first letter", "second letter", "copyright", "third letter", "fourth letter"}) {
      const Box2d& ink = text.characterInk[topToBottom.size()];
      topToBottom.emplace_back((ink.topLeft.y + ink.bottomRight.y) / 2, name);
    }
    std::sort(topToBottom.begin(), topToBottom.end());
    EXPECT_THAT(topToBottom,
                ElementsAre(Pair(testing::_, "fourth letter"), Pair(testing::_, "third letter"),
                            Pair(testing::_, "copyright"), Pair(testing::_, "second letter"),
                            Pair(testing::_, "first letter")));
  }
}

TEST_P(RotatedArabicTest, CharactersOfAlternatingFacesStayWithinTheShapingBudget) {
  // Each character is shaped alone. The Arabic letter makes the engine resolve the text direction.
  constexpr size_t kPairs = 300;
  for (const auto& [first, second] :
       {std::pair{std::string_view("a"), std::string_view("b")},
        std::pair{std::string_view("&#x201C;"), std::string_view("&#x201D;")}}) {
    SCOPED_TRACE(first);
    std::string content = "&#x633;";
    for (size_t i = 0; i < kPairs; ++i) {
      content.append(first).append(second);
    }
    const LaidOutText text =
        layoutWithRanges("<text font-size='1' writing-mode='vertical-rl'>" + content + "</text>",
                         ReadFont(kAmiri), {{U'a', U'a'}, {0x201C, 0x201C}, {0x600, 0x6FF}},
                         ReadFont(kSourceSans), {{U'b', U'b'}, {0x201D, 0x201D}});
    EXPECT_THAT(text.glyphs, SizeIs(2 * kPairs + 1));
  }
}

TEST_P(RotatedArabicTest, ElementsInAFallbackFaceStayWithinTheShapingBudget) {
  // The first face has the space, so it is the primary face, but it lacks the quotation mark. The
  // mark is shaped with both faces, each time as vertical and as rotated text, and kerned with the
  // mark before.
  constexpr size_t kMarks = 300;
  std::string content = "&#x633;";
  for (size_t i = 0; i < kMarks; ++i) {
    content += "<tspan>&#x201D;</tspan>";
  }
  const LaidOutText text = layoutWithRanges(
      "<text font-size='1' writing-mode='vertical-rl'>" + content + "</text>", ReadFont(kAmiri),
      {{U' ', U' '}, {0x600, 0x6FF}}, ReadFont(kSourceSans), {{0x201D, 0x201D}});
  EXPECT_THAT(text.glyphs, SizeIs(kMarks + 1));
}

/// Only the full backend applies ligatures.
class TextLetterSpacingLigatureTest : public TextBaselineOrientationTest {};

INSTANTIATE_TEST_SUITE_P(FullBackend, TextLetterSpacingLigatureTest, testing::Values(Backend::Full),
                         [](const auto&) { return "Full"; });

TEST_P(TextLetterSpacingLigatureTest, SpacedCharactersDoNotFormOptionalLigatures) {
  const auto glyphs = [&](std::string_view attributes, std::string_view content) {
    return layout("<text font-size='20' " + std::string(attributes) + ">" + std::string(content) +
                      "</text>",
                  kAmiri)
        .glyphIndices();
  };
  EXPECT_THAT(glyphs("", "fi"), SizeIs(1));
  const auto spaced = glyphs("letter-spacing='2'", "fi");
  EXPECT_THAT(spaced, SizeIs(2));
  EXPECT_THAT(glyphs("letter-spacing='-1'", "fi"), testing::ElementsAreArray(spaced));
  EXPECT_THAT(glyphs("letter-spacing='2'", "f<tspan fill='red'>i</tspan>"),
              testing::ElementsAreArray(spaced));
}

TEST_P(TextLetterSpacingLigatureTest, SpacingKeepsEmojiSequencesWhole) {
  // A rainbow flag: U+1F3F3 U+200D U+1F308, which this font composes with `liga`.
  const auto glyphs = [&](std::string_view attributes) {
    return layout("<text font-size='20' " + std::string(attributes) +
                      ">&#x1F3F3;&#x200D;&#x1F308;</text>",
                  kTwemoji)
        .glyphIndices();
  };
  const auto normal = glyphs("");
  EXPECT_THAT(normal, SizeIs(1));
  EXPECT_THAT(glyphs("letter-spacing='2'"), testing::ElementsAreArray(normal));
}

}  // namespace
}  // namespace donner::svg
