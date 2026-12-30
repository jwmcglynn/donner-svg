/**
 * Document-level tests for the `color-scheme` property: the values that system colors such as
 * `Canvas` have on each element, and in each place that takes a color.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/css/Color.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/components/resources/SubDocumentCache.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

using testing::Eq;
using testing::Optional;

namespace donner::svg {
namespace {

using css::Color;
using css::ColorScheme;
using css::RGBA;

const RGBA kBlack = RGBA::RGB(0, 0, 0);
const RGBA kWhite = RGBA::RGB(255, 255, 255);
/// The value of `Canvas` in a dark color scheme. It is white in a light one.
const RGBA kDarkCanvas = RGBA::RGB(0x12, 0x12, 0x12);

/// An 8x8 document with \p content and \p rootStyle as the style of its root.
std::string Svg(std::string_view rootStyle, std::string_view content) {
  return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"8\" style=\"" +
         std::string(rootStyle) + "\">" + std::string(content) + "</svg>";
}

SVGDocument Parse(std::string_view source, ColorScheme preferred = ColorScheme::Light,
                  SVGDocument::Settings settings = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SVGDocument> parsed = parser::SVGParser::ParseSVG(
      source, warnings, parser::SVGParser::Options(), std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed.result());
  document.setMediaSettings({.colorScheme = preferred});
  return document;
}

/// Draws \p document one second after its animations start.
RendererBitmap Render(SVGDocument& document) {
  document.setTime(1.0);
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

/// The computed style of the element with the id `r`.
PropertyRegistry Style(SVGDocument& document) {
  return document.querySelector("#r").value().getComputedStyle();
}

auto ColorIs(RGBA color) {
  return testing::ResultOf(
      "color", [](const PropertyRegistry& style) { return style.color.get(); },
      Optional(Eq(Color(color))));
}

auto FillIs(RGBA color) {
  return testing::ResultOf(
      "fill", [](const PropertyRegistry& style) { return style.fill.get(); },
      Optional(Eq(PaintServer(PaintServer::Solid(Color(color))))));
}

/// Number of embedded documents that \p document has loaded.
std::size_t LoadedDocuments(SVGDocument& document) {
  return document.registry().ctx().get<components::SubDocumentCache>().securityStats().documents;
}

/// \p text with each `%` replaced by \p color.
std::string WithColor(std::string_view text, std::string_view color) {
  std::string result;
  for (const char c : text) {
    if (c == '%') {
      result += color;
    } else {
      result += c;
    }
  }
  return result;
}

std::string DataUrl(std::string_view source) {
  constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string result = "data:image/svg+xml,";
  for (const unsigned char value : source) {
    result += '%';
    result += kHex[value >> 4];
    result += kHex[value & 15];
  }
  return result;
}

/// URL of a document that shows a system color on the left, and on the right a color that depends
/// on `prefers-color-scheme`.
std::string ThemedDocumentUrl() {
  return DataUrl(Svg("color-scheme: light dark",
                     "<style>.m { fill: red }"
                     "@media (prefers-color-scheme: dark) { .m { fill: lime } }</style>"
                     "<rect width='4' height='8' fill='canvas'/>"
                     "<rect class='m' x='4' width='4' height='8'/>"));
}

/// URL of a document that looks like \ref ThemedDocumentUrl with the preference \p scheme, without
/// a dependency on it.
std::string PlainDocumentUrl(ColorScheme scheme) {
  const bool isDark = scheme == ColorScheme::Dark;
  return DataUrl(Svg(
      "", std::string("<rect width='4' height='8' fill='") + (isDark ? "#121212" : "#ffffff") +
              "'/><rect x='4' width='4' height='8' fill='" + (isDark ? "lime" : "red") + "'/>"));
}

/// Content that draws the document \p url through an `<image>` with the id \p id and \p style.
std::string EmbedWithImage(std::string_view id, std::string_view url, std::string_view style) {
  return "<image width='8' height='8' id='" + std::string(id) + "' style='" + std::string(style) +
         "' href='" + std::string(url) + "'/>";
}

/// Content that draws the document \p url through an `<feImage>` with \p style.
std::string EmbedWithFeImage(std::string_view url, std::string_view style) {
  return "<filter id='f' x='0' y='0' width='1' height='1'><feImage style='" + std::string(style) +
         "' href='" + std::string(url) +
         "'/></filter><rect width='8' height='8' filter='url(#f)'/>";
}

TEST(SVGColorSchemeTests, UsedSchemeSelectsTheSystemColor) {
  struct Case {
    std::string_view value;
    RGBA preferLight;
    RGBA preferDark;
  };
  const Case cases[] = {
      {"normal", kWhite, kWhite},
      {"light", kWhite, kWhite},
      {"dark", kDarkCanvas, kDarkCanvas},
      {"only dark", kDarkCanvas, kDarkCanvas},
      {"light dark", kWhite, kDarkCanvas},
      {"dark light", kWhite, kDarkCanvas},
      {"sepia dark", kDarkCanvas, kDarkCanvas},
      {"sepia", kWhite, kWhite},
  };
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testCase.value);
    const std::string source = Svg("", "<rect id=\"r\" fill=\"canvas\" style=\"color-scheme: " +
                                           std::string(testCase.value) + "\"/>");
    SVGDocument light = Parse(source, ColorScheme::Light);
    EXPECT_THAT(Style(light), FillIs(testCase.preferLight));
    SVGDocument dark = Parse(source, ColorScheme::Dark);
    EXPECT_THAT(Style(dark), FillIs(testCase.preferDark));
  }
}

TEST(SVGColorSchemeTests, PreferenceWithoutTheColorSchemePropertyChangesNothing) {
  SVGDocument document = Parse(Svg("", "<rect id='r' fill='canvas'/>"), ColorScheme::Dark);
  EXPECT_THAT(Style(document), FillIs(kWhite));
  EXPECT_THAT(Style(document), ColorIs(kBlack));
}

TEST(SVGColorSchemeTests, SchemeOfTheDeclaringElementCounts) {
  struct Case {
    std::string_view description;
    std::string_view content;  //!< Content of a root with a dark color scheme.
    RGBA fill;
  };
  const Case cases[] = {
      {"the scheme inherits", "<g><rect id='r' fill='canvas'/></g>", kDarkCanvas},
      {"an inherited color stays the same",
       "<g fill='canvas'><rect id='r' style='color-scheme: light'/></g>", kDarkCanvas},
      {"a declared color follows its element",
       "<g fill='canvas'><rect id='r' style='color-scheme: light; fill: canvas'/></g>", kWhite},
      {"initial is normal", "<rect id='r' style='color-scheme: initial; fill: canvas'/>", kWhite},
      {"unset inherits", "<rect id='r' style='color-scheme: unset; fill: canvas'/>", kDarkCanvas},
      {"a custom property keeps the name",
       "<g style='--c: canvas'><rect id='r' style='color-scheme: light; fill: var(--c)'/></g>",
       kWhite},
      {"the scheme can come from a custom property",
       "<rect id='r' style='--s: light; color-scheme: var(--s); fill: canvas'/>", kWhite},
      {"the scheme can come from a stylesheet",
       "<style>rect { color-scheme: light; fill: canvas }</style><rect id='r'/>", kWhite},
      {"there is no attribute", "<rect id='r' color-scheme='light' fill='canvas'/>", kDarkCanvas},
  };
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testCase.description);
    SVGDocument document = Parse(Svg("color-scheme: dark", testCase.content));
    EXPECT_THAT(Style(document), FillIs(testCase.fill));
  }
}

TEST(SVGColorSchemeTests, InitialColorIsCanvasText) {
  struct Case {
    std::string_view description;
    std::string_view rootStyle;
    std::string_view content;
    RGBA color;
  };
  const Case cases[] = {
      {"light", "", "<rect id='r'/>", kBlack},
      {"dark root", "color-scheme: dark", "<rect id='r'/>", kWhite},
      {"dark root with inherit", "color-scheme: dark; color: inherit", "<rect id='r'/>", kWhite},
      {"initial", "color-scheme: dark; color: red", "<rect id='r' color='initial'/>", kWhite},
      {"computed on the root", "", "<rect id='r' style='color-scheme: dark'/>", kBlack},
      {"initial in a dark child", "", "<rect id='r' style='color-scheme: dark; color: initial'/>",
       kWhite},
      {"light child of a dark root", "color-scheme: dark",
       "<rect id='r' style='color-scheme: light'/>", kWhite},
  };
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testCase.description);
    SVGDocument document = Parse(Svg(testCase.rootStyle, testCase.content));
    EXPECT_THAT(Style(document), ColorIs(testCase.color));
    EXPECT_THAT(Style(document), FillIs(kBlack)) << "the initial fill is always black";
  }
}

TEST(SVGColorSchemeTests, EveryColorPropertyComputesToAPlainColor) {
  SVGDocument document =
      Parse(Svg("",
                "<rect id='r' style='color-scheme: dark; color: canvas; background-color: canvas;"
                " flood-color: canvas; stop-color: canvas; lighting-color: canvas; fill: canvas;"
                " stroke: url(#none) canvas; text-decoration-color: canvas'/>"));
  const PropertyRegistry style = Style(document);
  const auto isDarkCanvas = Optional(Eq(Color(kDarkCanvas)));
  EXPECT_THAT(style.color.get(), isDarkCanvas);
  EXPECT_THAT(style.backgroundColor.get(), isDarkCanvas);
  EXPECT_THAT(style.floodColor.get(), isDarkCanvas);
  EXPECT_THAT(style.stopColor.get(), isDarkCanvas);
  EXPECT_THAT(style.lightingColor.get(), isDarkCanvas);
  EXPECT_THAT(style.textDecorationColor.get(), isDarkCanvas);
  EXPECT_THAT(style, FillIs(kDarkCanvas));
  EXPECT_THAT(style.stroke.get(), Optional(Eq(PaintServer(PaintServer::ElementReference(
                                      Reference("#none"), Color(kDarkCanvas))))));
}

TEST(SVGColorSchemeTests, EveryPlaceThatTakesAColorDrawsTheDarkValue) {
  struct Case {
    std::string_view label;    //!< Also the name of the images of a failure.
    std::string_view content;  //!< Content with `%` for the color.
    std::optional<RendererBackendFeature> feature = std::nullopt;
  };
  constexpr auto kFilters = RendererBackendFeature::FilterEffects;
  constexpr auto kText = RendererBackendFeature::Text;
  const Case cases[] = {
      {"color_scheme_fill", "<rect width='8' height='8' fill='%'/>"},
      {"color_scheme_stroke", "<path d='M0 4H8' stroke-width='8' stroke='%'/>"},
      {"color_scheme_paint_fallback", "<rect width='8' height='8' fill='url(#none) %'/>"},
      {"color_scheme_current_color",
       "<g color='%'><rect width='8' height='8' fill='currentColor'/></g>"},
      {"color_scheme_stop_attribute",
       "<linearGradient id='p'><stop stop-color='%'/></linearGradient>"
       "<rect width='8' height='8' fill='url(#p)'/>"},
      {"color_scheme_stop_style",
       "<linearGradient id='p'><stop style='stop-color: %'/></linearGradient>"
       "<rect width='8' height='8' fill='url(#p)'/>"},
      {"color_scheme_context_fill",
       "<marker id='m' markerUnits='userSpaceOnUse' markerWidth='8' markerHeight='8'>"
       "<rect width='8' height='8' fill='context-fill'/></marker>"
       "<path d='M0 0H8' fill='%' marker-start='url(#m)'/>"},
      {"color_scheme_use",
       "<defs><rect id='r' width='8' height='8' fill='%'/></defs><use href='#r'/>"},
      {"color_scheme_animate",
       "<rect width='8' height='8'><animate attributeName='fill' from='%' to='%' dur='9s'/>"
       "</rect>"},
      {"color_scheme_animate_set",
       "<rect width='8' height='8'><set attributeName='fill' to='%'/></rect>"},
      {"color_scheme_animate_current_color",
       "<rect width='8' height='8' fill='currentColor'><set attributeName='color' to='%'/></rect>"},
      {"color_scheme_mask_linear_gradient",
       "<rect width='8' height='8' style='mask: linear-gradient(%, %) luminance'/>"},
      {"color_scheme_mask_current_color",
       "<rect width='8' height='8' style='color: %;"
       " mask: radial-gradient(currentcolor, currentcolor) luminance'/>"},
      {"color_scheme_flood_attribute",
       "<filter id='f' x='0' y='0' width='1' height='1'><feFlood flood-color='%'/></filter>"
       "<rect width='8' height='8' filter='url(#f)'/>",
       kFilters},
      {"color_scheme_flood_style",
       "<filter id='f' x='0' y='0' width='1' height='1'><feFlood style='flood-color: %'/></filter>"
       "<rect width='8' height='8' filter='url(#f)'/>",
       kFilters},
      {"color_scheme_drop_shadow_element",
       "<filter id='f' x='0' y='0' width='2' height='1'>"
       "<feDropShadow dx='8' dy='0' stdDeviation='0' flood-color='%'/></filter>"
       "<rect x='-8' width='8' height='8' filter='url(#f)'/>",
       kFilters},
      {"color_scheme_drop_shadow_function",
       "<rect width='4' height='8' style='filter: drop-shadow(4px 0 0 %)'/>", kFilters},
      {"color_scheme_lighting",
       "<filter id='f' x='0' y='0' width='1' height='1'><feDiffuseLighting lighting-color='%'>"
       "<feDistantLight azimuth='0' elevation='90'/></feDiffuseLighting></filter>"
       "<rect width='8' height='8' filter='url(#f)'/>",
       kFilters},
      {"color_scheme_text", "<text y='8' font-size='10' fill='%'>MM</text>", kText},
      {"color_scheme_text_decoration",
       "<text y='6' font-size='10' fill='none' style='text-decoration: underline %'>MM</text>",
       kText},
      {"color_scheme_first_line",
       "<style>text::first-line { fill: % }</style><text y='8' font-size='10'>MM</text>", kText},
      {"color_scheme_first_letter_of_use",
       "<style>text::first-letter { fill: % }</style>"
       "<defs><text id='t' y='8' font-size='10'>MM</text></defs><use href='#t'/>",
       kText},
  };
  for (const Case& testCase : cases) {
    if (testCase.feature && !ActiveRendererSupportsFeature(*testCase.feature)) {
      continue;
    }
    SCOPED_TRACE(testCase.label);
    SVGDocument dark = Parse(Svg("color-scheme: dark", WithColor(testCase.content, "canvas")));
    SVGDocument plainDark = Parse(Svg("", WithColor(testCase.content, "#121212")));
    SVGDocument plainLight = Parse(Svg("", WithColor(testCase.content, "#ffffff")));
    const RendererBitmap expected = Render(plainDark);
    EXPECT_THAT(editor::tests::IdentityMismatchCount(expected, Render(plainLight), testCase.label),
                testing::Gt(0))
        << "the color does not change the picture";
    editor::tests::CompareBitmapToBitmap(Render(dark), expected, testCase.label,
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(SVGColorSchemeTests, PreferenceAndStyleChangesRestyle) {
  SVGDocument document = Parse(
      Svg("color-scheme: light dark", "<g><rect id='r' width='8' height='8' fill='canvas'/></g>"));
  Renderer renderer;
  const auto expectDrawn = [&](RGBA color, std::string_view colorName) {
    SCOPED_TRACE(colorName);
    EXPECT_THAT(Style(document), FillIs(color));
    renderer.draw(document);
    SVGDocument plain =
        Parse(Svg("", WithColor("<rect width='8' height='8' fill='%'/>", colorName)));
    editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Render(plain),
                                         "color_scheme_restyle",
                                         editor::tests::PixelmatchIdentityParams());
  };
  expectDrawn(kWhite, "#ffffff");
  document.setMediaSettings({.colorScheme = ColorScheme::Dark});
  expectDrawn(kDarkCanvas, "#121212");
  document.setMediaSettings({});
  expectDrawn(kWhite, "#ffffff");

  (void)document.svgElement().setAttribute("style", "color-scheme: dark");
  expectDrawn(kDarkCanvas, "#121212");
  (void)document.querySelector("g").value().setAttribute("style", "color-scheme: light");
  expectDrawn(kWhite, "#ffffff");
  document.querySelector("g").value().removeAttribute("style");
  expectDrawn(kDarkCanvas, "#121212");
}

/// The preference also reaches styles that were queried before the document is drawn for the first
/// time.
TEST(SVGColorSchemeTests, PreferenceChangesStylesBeforeTheFirstDrawing) {
  SVGDocument document =
      Parse(Svg("color-scheme: light dark", "<rect id='r' width='8' height='8' fill='canvas'/>"));
  ASSERT_THAT(Style(document), FillIs(kWhite));
  document.setMediaSettings({.colorScheme = ColorScheme::Dark});

  // No query here, because it would compute the styles again and hide a stale one from the drawing.
  SVGDocument plain = Parse(Svg("", "<rect width='8' height='8' fill='#121212'/>"));
  editor::tests::CompareBitmapToBitmap(Render(document), Render(plain),
                                       "color_scheme_before_the_first_drawing",
                                       editor::tests::PixelmatchIdentityParams());
  EXPECT_THAT(Style(document), FillIs(kDarkCanvas));
}

TEST(SVGColorSchemeTests, PreferenceReachesAnImageWithoutAStylesheet) {
  const std::string source =
      Svg("",
          "<image width='8' height='8' href='data:image/svg+xml,"
          "%3Csvg%20xmlns=%22http://www.w3.org/2000/"
          "svg%22%20style=%22color-scheme:%20light%20dark%22%3E"
          "%3Crect%20width=%228%22%20height=%228%22%20fill=%22canvas%22/%3E%3C/svg%3E'/>");
  SVGDocument document = Parse(source);
  Renderer renderer;
  for (const auto& [preferred, color] :
       {std::pair(ColorScheme::Light, "#ffffff"), std::pair(ColorScheme::Dark, "#121212"),
        std::pair(ColorScheme::Light, "#ffffff")}) {
    SCOPED_TRACE(color);
    document.setMediaSettings({.colorScheme = preferred});
    renderer.draw(document);
    SVGDocument plain = Parse(Svg("", WithColor("<rect width='8' height='8' fill='%'/>", color)));
    editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), Render(plain),
                                         "color_scheme_image_preference",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(SVGColorSchemeTests, ImagePassesItsSchemeToItsDocument) {
  struct Case {
    std::string_view style;
    ColorScheme preferLight;
    ColorScheme preferDark;
  };
  const Case cases[] = {
      {"", ColorScheme::Light, ColorScheme::Dark},
      {"color-scheme: normal", ColorScheme::Light, ColorScheme::Dark},
      {"color-scheme: sepia", ColorScheme::Light, ColorScheme::Dark},
      {"color-scheme: light dark", ColorScheme::Light, ColorScheme::Dark},
      {"color-scheme: light", ColorScheme::Light, ColorScheme::Light},
      {"color-scheme: dark", ColorScheme::Dark, ColorScheme::Dark},
  };
  const std::string themed = ThemedDocumentUrl();
  const std::string nested = DataUrl(Svg("", EmbedWithImage("e", themed, "")));
  for (const Case& testCase : cases) {
    const std::pair<std::string_view, std::string> sources[] = {
        {"on the element", Svg("", EmbedWithImage("e", themed, testCase.style))},
        {"inherited", Svg(testCase.style, EmbedWithImage("e", themed, ""))},
        {"through a document in between", Svg("", EmbedWithImage("e", nested, testCase.style))},
    };
    for (const auto& [description, source] : sources) {
      for (const auto& [preferred, expected] :
           {std::pair(ColorScheme::Light, testCase.preferLight),
            std::pair(ColorScheme::Dark, testCase.preferDark)}) {
        SCOPED_TRACE(testing::Message()
                     << "'" << testCase.style << "' " << description << ", the outer document is "
                     << (preferred == ColorScheme::Dark ? "dark" : "light"));
        SVGDocument document = Parse(source, preferred);
        SVGDocument plain = Parse(Svg("", EmbedWithImage("e", PlainDocumentUrl(expected), "")));
        editor::tests::CompareBitmapToBitmap(Render(document), Render(plain), "color_scheme_image",
                                             editor::tests::PixelmatchIdentityParams());
      }
    }
  }
}

TEST(SVGColorSchemeTests, ImagesOfOneFileHaveDifferentSchemes) {
  const auto twoPlaces = [](std::string_view left, std::string_view leftStyle,
                            std::string_view right, std::string_view rightStyle) {
    return Svg("", EmbedWithImage("a", left, leftStyle) + "<g transform='translate(4 0)'>" +
                       EmbedWithImage("b", right, rightStyle) + "</g>");
  };
  const std::string themed = ThemedDocumentUrl();
  SVGDocument document =
      Parse(twoPlaces(themed, "color-scheme: light", themed, "color-scheme: dark"));
  Renderer renderer;
  const auto expectDrawn = [&](ColorScheme left, ColorScheme right) {
    SVGDocument plain = Parse(twoPlaces(PlainDocumentUrl(left), "", PlainDocumentUrl(right), ""));
    const RendererBitmap expected = Render(plain);
    for (const std::string_view draw : {"first draw", "second draw"}) {
      SCOPED_TRACE(draw);
      renderer.draw(document);
      editor::tests::CompareBitmapToBitmap(renderer.takeSnapshot(), expected,
                                           "color_scheme_image_places",
                                           editor::tests::PixelmatchIdentityParams());
    }
  };
  expectDrawn(ColorScheme::Light, ColorScheme::Dark);
  EXPECT_THAT(LoadedDocuments(document), Eq(1u));

  (void)document.querySelector("#a").value().setAttribute("style", "color-scheme: dark");
  (void)document.querySelector("#b").value().setAttribute("style", "color-scheme: light");
  expectDrawn(ColorScheme::Dark, ColorScheme::Light);

  SVGDocument withoutSchemes = Parse(twoPlaces(themed, "", themed, ""));
  (void)Render(withoutSchemes);
  EXPECT_THAT(LoadedDocuments(withoutSchemes), Eq(1u));
}

/// Returns the same file for every URL.
class SingleFileLoader final : public ResourceLoaderInterface {
public:
  explicit SingleFileLoader(std::string_view source) : bytes_(source.begin(), source.end()) {}

  std::variant<std::vector<std::uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view /*url*/) override {
    return bytes_;
  }

private:
  std::vector<std::uint8_t> bytes_;
};

// The content of an external <use> inherits the scheme from the <use>, not from its own document.
TEST(SVGColorSchemeTests, ExternalUseInheritsTheSchemeOfItsHost) {
  const std::string file =
      Svg("color-scheme: light", "<rect id='r' width='8' height='8' fill='canvas'/>");
  struct Case {
    std::string_view hostStyle;
    ColorScheme preferred;
    RGBA expected;
  };
  const Case cases[] = {
      {"color-scheme: dark", ColorScheme::Light, kDarkCanvas},
      {"color-scheme: light dark", ColorScheme::Dark, kDarkCanvas},
      {"color-scheme: light dark", ColorScheme::Light, kWhite},
      {"color-scheme: light", ColorScheme::Dark, kWhite},
      {"", ColorScheme::Dark, kWhite},
  };
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testing::Message()
                 << "'" << testCase.hostStyle << "', the user prefers "
                 << (testCase.preferred == ColorScheme::Dark ? "dark" : "light"));
    SVGDocument::Settings settings;
    settings.resourceLoader = std::make_unique<SingleFileLoader>(file);
    SVGDocument document = Parse(Svg(testCase.hostStyle, "<use href='file.svg#r'/>"),
                                 testCase.preferred, std::move(settings));
    SVGDocument plain = Parse(
        Svg("", "<rect width='8' height='8' fill='" + testCase.expected.toHexString() + "'/>"));
    editor::tests::CompareBitmapToBitmap(Render(document), Render(plain),
                                         "color_scheme_external_use",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

// No browser passes the scheme of an <feImage> to its document, and the specification does not ask
// for it.
TEST(SVGColorSchemeTests, FeImageKeepsThePreferenceOfTheOuterDocument) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "the renderer has no filter effects";
  }
  const std::string themed = ThemedDocumentUrl();
  for (const std::string_view style : {"color-scheme: light", "color-scheme: dark"}) {
    for (const ColorScheme preferred : {ColorScheme::Light, ColorScheme::Dark}) {
      SCOPED_TRACE(testing::Message() << style << ", the outer document is "
                                      << (preferred == ColorScheme::Dark ? "dark" : "light"));
      SVGDocument plain = Parse(Svg("", EmbedWithFeImage(PlainDocumentUrl(preferred), "")));
      const RendererBitmap expected = Render(plain);
      for (const std::string& source :
           {Svg("", EmbedWithFeImage(themed, style)), Svg(style, EmbedWithFeImage(themed, ""))}) {
        SVGDocument document = Parse(source, preferred);
        editor::tests::CompareBitmapToBitmap(Render(document), expected, "color_scheme_fe_image",
                                             editor::tests::PixelmatchIdentityParams());
      }
    }
  }
}

}  // namespace
}  // namespace donner::svg
