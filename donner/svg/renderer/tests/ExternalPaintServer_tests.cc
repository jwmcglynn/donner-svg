/// @file
/// A `fill` or `stroke` that references a gradient in another file or in a `data:` URL paints like
/// the same gradient in the document itself, but with the styles of its own document.
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/Utils.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/resources/SubDocumentCache.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/FontCatalogTypes.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

using testing::_;
using testing::AllOf;
using testing::ElementsAre;
using testing::Field;
using testing::Gt;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::IsTrue;
using testing::Le;
using testing::Lt;
using testing::Optional;
using testing::SizeIs;
using testing::StartsWith;
using testing::UnorderedElementsAre;
using testing::VariantWith;

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::ExpectMismatchCountAbove;
using editor::tests::PixelmatchIdentityParams;

#if DONNER_THREADING_ENABLED
constexpr bool kThreadingEnabled = true;
#else
constexpr bool kThreadingEnabled = false;
#endif

/// The files that an application has, and what documents requested from it.
struct FileServer {
  std::map<std::string, std::string, std::less<>> files;
  std::set<std::string, std::less<>> tooLarge;  //!< URLs of files over the limit of the loader.
  std::function<void()> onRequest;              //!< Runs before each answer, if set.
  std::vector<std::string> requests;            //!< Every requested URL, in order.
};

/// Serves the files of a \ref FileServer under their exact names.
class RecordingLoader final : public ResourceLoaderInterface {
public:
  explicit RecordingLoader(std::shared_ptr<FileServer> server) : server_(std::move(server)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    server_->requests.emplace_back(url);
    if (server_->onRequest) {
      server_->onRequest();
    }
    if (server_->tooLarge.contains(url)) {
      return ResourceLoaderError::TooLarge;
    }
    const auto it = server_->files.find(url);
    if (it == server_->files.end()) {
      return ResourceLoaderError::NotFound;
    }
    return std::vector<uint8_t>(it->second.begin(), it->second.end());
  }

private:
  std::shared_ptr<FileServer> server_;
};

std::string Svg(std::string_view attributes, std::string_view content) {
  return "<svg xmlns=\"http://www.w3.org/2000/svg\" " + std::string(attributes) + ">" +
         std::string(content) + "</svg>";
}

/// A 32x32 document holding \p content.
std::string Host(std::string_view content) {
  return Svg("width=\"32\" height=\"32\"", content);
}

/// \p file as a base64 `data:` URL.
std::string DataUrl(std::string_view file) {
  return "data:image/svg+xml;base64," +
         EncodeBase64Data(std::vector<uint8_t>(file.begin(), file.end()));
}

/// A `url()` for the element \p id of a document that holds \p content.
std::string PaintUrl(std::string_view content, std::string_view id = "g") {
  return "url(" + DataUrl(Svg("", content)) + "#" + std::string(id) + ")";
}

SVGDocument Parse(std::string_view source, SVGDocument::Settings settings = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(source, warnings, parser::SVGParser::Options(),
                                            std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  return std::move(parsed).result();
}

/// Parse \p source as a document whose application has the files of \p server.
SVGDocument ParseWithFiles(std::string_view source, const std::shared_ptr<FileServer>& server,
                           ProcessingMode mode = ProcessingMode::DynamicInteractive) {
  SVGDocument::Settings settings;
  settings.processingMode = mode;
  settings.resourceLoader = std::make_unique<RecordingLoader>(server);
  return Parse(source, std::move(settings));
}

SVGElement Get(SVGDocument& document, std::string_view selector) {
  std::optional<SVGElement> element = document.querySelector(selector);
  UTILS_RELEASE_ASSERT_MSG(element.has_value(), "test document is missing the queried element");
  return *element;
}

RendererBitmap Draw(SVGDocument& document) {
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

RendererBitmap DrawHost(std::string_view content) {
  SVGDocument document = Parse(Host(content));
  return Draw(document);
}

/// Checks that \p document looks like a document with \p expectedContent.
void ExpectDraws(SVGDocument& document, std::string_view expectedContent, std::string_view label) {
  CompareBitmapToBitmap(Draw(document), DrawHost(expectedContent),
                        "external_paint_" + std::string(label), PixelmatchIdentityParams());
}

void ExpectSameDrawing(std::string_view content, std::string_view expectedContent,
                       std::string_view label) {
  SVGDocument document = Parse(Host(content));
  ExpectDraws(document, expectedContent, label);
}

/// Checks that \p content does not look like \p otherContent. A test that compares two drawings
/// proves nothing if what it is about cannot be seen in them.
void ExpectDifferentDrawing(std::string_view content, std::string_view otherContent,
                            std::string_view label) {
  ExpectMismatchCountAbove(DrawHost(content), DrawHost(otherContent),
                           "external_paint_differs_" + std::string(label), 0);
}

/// Number of linear gradients that \p document holds ready to paint with.
size_t LinearGradientCount(SVGDocument& document) {
  const DocumentReadAccess access = document.readAccess();
  return access.registry().view<const components::ComputedLinearGradientComponent>().size();
}

components::SubDocumentCache::SecurityStats CacheStats(SVGDocument& document) {
  const DocumentReadAccess access = document.readAccess();
  const auto* cache = access.registry().ctx().find<components::SubDocumentCache>();
  return cache != nullptr ? cache->securityStats() : components::SubDocumentCache::SecurityStats();
}

/// How often each of three frames of \p document walks everything that the document retains, to
/// check the limits for embedded documents. A shape changes before each frame but the first.
std::vector<size_t> FamilyBindsPerFrame(SVGDocument& document) {
  std::vector<size_t> result;
  size_t before = 0;
  for (int frame = 0; frame < 3; ++frame) {
    if (frame != 0) {
      Get(document, "rect").setAttribute("width", std::to_string(frame));
    }
    Draw(document);
    const DocumentReadAccess access = document.readAccess();
    const auto* cache = access.registry().ctx().find<components::SubDocumentCache>();
    const size_t after = cache != nullptr ? cache->familyBinds() : 0;
    result.push_back(after - before);
    before = after;
  }
  return result;
}

/// A linear gradient from \p from to \p to.
std::string Linear(std::string_view from, std::string_view to, std::string_view attributes = "") {
  return "<linearGradient id=\"g\" " + std::string(attributes) + "><stop stop-color=\"" +
         std::string(from) + "\"/><stop offset=\"1\" stop-color=\"" + std::string(to) +
         "\"/></linearGradient>";
}

/// Shapes and text that paint with \p paint, once for each way to use it.
struct PaintUse {
  std::string_view label;
  std::function<std::string(std::string_view paint)> content;
  bool drawsText = false;
};

std::vector<PaintUse> PaintUses() {
  std::vector<PaintUse> uses = {
      {"fill",
       [](std::string_view paint) {
         return "<rect x=\"2\" y=\"4\" width=\"28\" height=\"20\" fill=\"" + std::string(paint) +
                "\"/>";
       }},
      {"stroke",
       [](std::string_view paint) {
         return "<circle cx=\"16\" cy=\"16\" r=\"10\" fill=\"none\" stroke-width=\"6\" stroke=\"" +
                std::string(paint) + "\"/>";
       }},
      {"text",
       [](std::string_view paint) {
         return "<text x=\"1\" y=\"26\" font-size=\"28\" fill=\"" + std::string(paint) +
                "\">AB</text>";
       },
       /*drawsText=*/true},
      {"span_fill",
       [](std::string_view paint) {
         return "<text x=\"1\" y=\"26\" font-size=\"28\">A<tspan fill=\"" + std::string(paint) +
                "\">B</tspan></text>";
       },
       /*drawsText=*/true},
      {"span_stroke",
       [](std::string_view paint) {
         return "<text x=\"1\" y=\"26\" font-size=\"28\">A<tspan fill=\"none\" stroke-width=\"3\" "
                "stroke=\"" +
                std::string(paint) + "\">B</tspan></text>";
       },
       /*drawsText=*/true},
      {"decoration",
       [](std::string_view paint) {
         return "<text x=\"1\" y=\"24\" font-size=\"28\" text-decoration=\"underline\" fill=\"" +
                std::string(paint) + "\"><tspan fill=\"black\">AB</tspan></text>";
       },
       /*drawsText=*/true},
      {"use",
       [](std::string_view paint) {
         return "<defs><rect id=\"r\" width=\"20\" height=\"20\"/></defs>"
                "<use href=\"#r\" x=\"4\" y=\"6\" fill=\"" +
                std::string(paint) + "\"/>";
       }},
      {"marker_context_fill",
       [](std::string_view paint) {
         return "<marker id=\"m\" markerWidth=\"4\" markerHeight=\"4\" refX=\"2\" refY=\"2\">"
                "<rect width=\"4\" height=\"4\" fill=\"context-fill\"/></marker>"
                "<path d=\"M8 8H24V24\" stroke=\"black\" stroke-width=\"3\" "
                "marker-start=\"url(#m)\" marker-end=\"url(#m)\" fill=\"" +
                std::string(paint) + "\"/>";
       }},
  };
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    std::erase_if(uses, [](const PaintUse& use) { return use.drawsText; });
  }
  return uses;
}

TEST(ExternalPaintServerTests, PaintsLikeAGradientInTheDocument) {
  const struct {
    std::string_view label;
    std::string gradient;
  } gradients[] = {
      {"linear", Linear("red", "blue")},
      {"linear_transform", Linear("lime", "blue",
                                  "gradientTransform=\"rotate(90 .5 .5)\" x2=\".5\" "
                                  "spreadMethod=\"reflect\"")},
      {"linear_user_space",
       Linear("yellow", "blue", "gradientUnits=\"userSpaceOnUse\" x1=\"6\" x2=\"24\"")},
      {"radial",
       "<radialGradient id=\"g\" fx=\".3\" r=\".6\"><stop stop-color=\"white\"/>"
       "<stop offset=\"1\" stop-color=\"purple\"/></radialGradient>"},
  };
  for (const auto& gradient : gradients) {
    for (const PaintUse& use : PaintUses()) {
      const std::string label = std::string(gradient.label) + "_" + std::string(use.label);
      SCOPED_TRACE(label);
      const std::string expected = gradient.gradient + use.content("url(#g)");
      ExpectDifferentDrawing(expected, use.content("none"), label);
      ExpectSameDrawing(use.content(PaintUrl(gradient.gradient)), expected, label);
    }
  }
}

TEST(ExternalPaintServerTests, UsesTheStylesOfItsOwnDocument) {
  const std::string file =
      "<style>.a { stop-color: red } </style><g color=\"blue\"><linearGradient id=\"g\">"
      "<stop class=\"a\"/><stop offset=\"1\" stop-color=\"currentColor\"/></linearGradient></g>";
  ExpectSameDrawing(
      "<style>stop, .a { stop-color: lime !important }</style>"
      "<rect width=\"32\" height=\"32\" color=\"lime\" fill=\"" +
          PaintUrl(file) + "\"/>",
      Linear("red", "blue") + "<rect width=\"32\" height=\"32\" fill=\"url(#g)\"/>", "own_styles");
}

TEST(ExternalPaintServerTests, FollowsTemplatesAndEscapedIdsInItsOwnDocument) {
  const std::string file =
      "<linearGradient id=\"base\"><stop stop-color=\"red\"/>"
      "<stop offset=\"1\" stop-color=\"blue\"/></linearGradient>"
      "<linearGradient id=\"a b\" href=\"#base\" x1=\".5\"/>";
  // The host's own element with the ID of the template is not used.
  ExpectSameDrawing(
      "<linearGradient id=\"base\"><stop stop-color=\"lime\"/></linearGradient>"
      "<rect width=\"32\" height=\"32\" fill=\"" +
          PaintUrl(file, "a%20b") + "\"/>",
      Linear("red", "blue", "x1=\".5\"") + "<rect width=\"32\" height=\"32\" fill=\"url(#g)\"/>",
      "template");
}

/// Percentages use the viewport around the gradient, in the document that defines it.
TEST(ExternalPaintServerTests, UserSpacePercentagesUseTheViewportOfItsOwnDocument) {
  const std::string gradient =
      Linear("red", "blue", "gradientUnits=\"userSpaceOnUse\" x2=\"100%\"");
  const std::string url = "url(" + DataUrl(Svg("viewBox=\"0 0 16 8\"", gradient)) + "#g)";
  ExpectSameDrawing("<rect width=\"32\" height=\"32\" fill=\"" + url + "\"/>",
                    Linear("red", "blue", "gradientUnits=\"userSpaceOnUse\" x2=\"16\"") +
                        "<rect width=\"32\" height=\"32\" fill=\"url(#g)\"/>",
                    "user_space_percentage");
}

TEST(ExternalPaintServerTests, InvalidReferencesUseTheFallback) {
  const std::string gradient = Linear("red", "blue");
  const std::string file = Svg("", gradient);
  const struct {
    std::string_view label;
    std::string url;
  } cases[] = {
      {"missing_id", DataUrl(file) + "#missing"},
      {"no_fragment", DataUrl(file)},
      {"empty_fragment", DataUrl(file) + "#"},
      {"long_fragment", DataUrl(file) + "#" + std::string(5000, 'g')},
      {"other_element", DataUrl(Svg("", "<rect id=\"g\"/>")) + "#g"},
      {"stop", DataUrl(Svg("", "<linearGradient><stop id=\"g\"/></linearGradient>")) + "#g"},
      {"pattern", DataUrl(Svg("",
                              "<pattern id=\"g\" width=\"1\" height=\"1\"><rect width=\"9\" "
                              "height=\"9\"/></pattern>")) +
                      "#g"},
      {"broken_base64", "data:image/svg+xml;base64,!!!!#g"},
      {"broken_xml", DataUrl("<svg xmlns=\"http://www.w3.org/2000/svg\"><linearGradient") + "#g"},
      {"other_type", "data:text/plain;base64," +
                         EncodeBase64Data(std::vector<uint8_t>(file.begin(), file.end())) + "#g"},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.label);
    for (const PaintUse& use : PaintUses()) {
      SCOPED_TRACE(use.label);
      const std::string label = std::string(test.label) + "_" + std::string(use.label);
      ExpectSameDrawing(use.content("url(" + test.url + ") lime"), use.content("lime"),
                        "fallback_" + label);
      ExpectSameDrawing(use.content("url(" + test.url + ")"), use.content("none"),
                        "no_fallback_" + label);
    }
  }
}

/// A `data:` URL needs no request, so every mode paints with it. A file needs a loader and a mode
/// that allows external resources.
TEST(ExternalPaintServerTests, RequestsOnlyFilesAndOnlyWhenTheyAreAllowed) {
  const std::string gradient = Linear("red", "blue");
  const std::string content =
      "<rect width=\"32\" height=\"16\" fill=\"" + PaintUrl(gradient) +
      "\"/><rect y=\"16\" width=\"32\" height=\"16\" fill=\"url(file.svg#g) lime\"/>";
  const std::string expected = gradient +
                               "<rect width=\"32\" height=\"16\" fill=\"url(#g)\"/>"
                               "<rect y=\"16\" width=\"32\" height=\"16\" fill=\"lime\"/>";
  for (const ProcessingMode mode : {ProcessingMode::DynamicInteractive,
                                    ProcessingMode::SecureAnimated, ProcessingMode::SecureStatic}) {
    for (const bool hasLoader : {false, true}) {
      SCOPED_TRACE(testing::Message()
                   << "mode " << static_cast<int>(mode) << ", loader " << hasLoader);
      const auto server = std::make_shared<FileServer>();
      SVGDocument::Settings settings;
      settings.processingMode = mode;
      if (hasLoader) {
        settings.resourceLoader = std::make_unique<RecordingLoader>(server);
      }
      SVGDocument document = Parse(Host(content), std::move(settings));
      ExpectDraws(document, expected, "modes");
      if (hasLoader && mode == ProcessingMode::DynamicInteractive) {
        EXPECT_THAT(server->requests, ElementsAre("file.svg"));
      } else {
        EXPECT_THAT(server->requests, IsEmpty());
      }
    }
  }
}

/// A document that is itself embedded as an image can use gradients from `data:` URLs.
TEST(ExternalPaintServerTests, WorksInsideAnEmbeddedDocument) {
  const std::string gradient = Linear("red", "blue");
  const std::string rect = "<rect width=\"32\" height=\"32\" fill=\"";
  const std::string outer = Host(rect + PaintUrl(gradient) + "\"/>");
  ExpectSameDrawing("<image width=\"32\" height=\"32\" href=\"" + DataUrl(outer) + "\"/>",
                    gradient + rect + "url(#g)\"/>", "in_image");
}

TEST(ExternalPaintServerTests, ChangesReachTheNextFrame) {
  const std::string redBlue = Linear("red", "blue");
  const std::string limeBlack = Linear("lime", "black", "gradientTransform=\"rotate(45)\"");
  const auto rect = [](std::string_view paint, std::string_view width = "32") {
    return "<rect id=\"r\" width=\"" + std::string(width) + "\" height=\"32\" fill=\"" +
           std::string(paint) + "\"/>";
  };
  SVGDocument document = Parse(Host(rect(PaintUrl(redBlue))));
  ExpectDraws(document, redBlue + rect("url(#g)"), "before");
  ExpectDraws(document, redBlue + rect("url(#g)"), "again");
  EXPECT_EQ(LinearGradientCount(document), 1u);

  SVGElement element = Get(document, "#r");
  element.setAttribute("fill", PaintUrl(limeBlack));
  ExpectDraws(document, limeBlack + rect("url(#g)"), "new_href");
  EXPECT_EQ(LinearGradientCount(document), 1u);

  // Layout discards the transforms of the frame before.
  element.setAttribute("width", "20");
  ExpectDraws(document, limeBlack + rect("url(#g)", "20"), "new_width");

  element.setAttribute("fill", PaintUrl(redBlue, "missing") + " orange");
  ExpectDraws(document, rect("orange", "20"), "fallback");
  element.setAttribute("fill", PaintUrl(redBlue, "missing") + " purple");
  ExpectDraws(document, rect("purple", "20"), "new_fallback");
  EXPECT_EQ(LinearGradientCount(document), 0u);

  element.setAttribute("fill", PaintUrl(redBlue));
  ExpectDraws(document, redBlue + rect("url(#g)", "20"), "restored");
  EXPECT_EQ(LinearGradientCount(document), 1u);
  element.remove();
  ExpectDraws(document, "", "removed");
  EXPECT_EQ(LinearGradientCount(document), 0u);
}

TEST(ExternalPaintServerTests, FollowsAnAnimationOfFill) {
  const std::string redBlue = Linear("red", "blue");
  const std::string limeBlack = Linear("lime", "black");
  SVGDocument document = Parse(Host("<rect width=\"32\" height=\"32\" fill=\"" + PaintUrl(redBlue) +
                                    "\"><set attributeName=\"fill\" begin=\"2s\" dur=\"2s\" to=\"" +
                                    PaintUrl(limeBlack) + "\"/></rect>"));
  const std::string rect = "<rect width=\"32\" height=\"32\" fill=\"url(#g)\"/>";
  for (const auto& [seconds, gradient] :
       {std::pair(1.0, redBlue), std::pair(3.0, limeBlack), std::pair(5.0, redBlue)}) {
    SCOPED_TRACE(seconds);
    document.setTime(seconds);
    ExpectDraws(document, gradient + rect, "animated");
    EXPECT_EQ(LinearGradientCount(document), 1u);
  }
}

TEST(ExternalPaintServerTests, FollowsTheMediaSettingsOfTheHost) {
  const std::string file =
      "<style>@media (prefers-color-scheme: dark) { stop { stop-color: lime } }"
      "</style>" +
      Linear("red", "blue");
  const std::string rect = "<rect width=\"32\" height=\"32\" fill=\"";
  const std::string direct = rect + PaintUrl(file) + "\"/>";
  const std::string nested =
      "<image width=\"32\" height=\"32\" href=\"" + DataUrl(Host(direct)) + "\"/>";
  for (const std::string& content : {direct, nested}) {
    SVGDocument document = Parse(Host(content));
    ExpectDraws(document, Linear("red", "blue") + rect + "url(#g)\"/>", "light");
    document.setMediaSettings(css::MediaSettings{.colorScheme = css::ColorScheme::Dark});
    ExpectDraws(document, Linear("lime", "lime") + rect + "url(#g)\"/>", "dark");
    document.setMediaSettings(css::MediaSettings());
    ExpectDraws(document, Linear("red", "blue") + rect + "url(#g)\"/>", "light_again");
  }
}

/// The system colors of a gradient follow the preference without a media query in its file.
TEST(ExternalPaintServerTests, SystemColorsFollowThePreferenceOfTheHost) {
  const std::string file =
      "<g style=\"color-scheme: light dark\">" + Linear("canvas", "canvas") + "</g>";
  const std::string rect = "<rect width=\"32\" height=\"32\" fill=\"";
  SVGDocument document = Parse(Host(rect + PaintUrl(file) + "\"/>"));
  ExpectDraws(document, Linear("#ffffff", "#ffffff") + rect + "url(#g)\"/>", "light");
  document.setMediaSettings(css::MediaSettings{.colorScheme = css::ColorScheme::Dark});
  ExpectDraws(document, Linear("#121212", "#121212") + rect + "url(#g)\"/>", "dark");
}

/// An image of the same URL evaluates its media queries for its own size.
TEST(ExternalPaintServerTests, IsIndependentOfAnImageOfTheSameUrl) {
  const std::string url =
      DataUrl(Svg("viewBox=\"0 0 8 8\"",
                  "<style>@media (max-width: 10px) { stop { stop-color: lime } }</style>" +
                      Linear("red", "blue") + "<rect width=\"8\" height=\"8\" fill=\"url(#g)\"/>"));
  const std::string gradient = Linear("red", "blue");
  SVGDocument document =
      Parse(Host("<rect id=\"r\" width=\"32\" height=\"16\" fill=\"url(" + url +
                 "#g)\"/><image y=\"20\" width=\"8\" height=\"8\" href=\"" + url + "\"/>"));
  const auto expected = [&](std::string_view height) {
    return gradient +
           "<linearGradient id=\"small\"><stop stop-color=\"lime\"/></linearGradient>"
           "<rect width=\"32\" height=\"" +
           std::string(height) +
           "\" fill=\"url(#g)\"/><rect y=\"20\" width=\"8\" height=\"8\" fill=\"url(#small)\"/>";
  };
  ExpectDraws(document, expected("16"), "same_url_as_image");
  Get(document, "#r").setAttribute("height", "10");
  ExpectDraws(document, expected("10"), "same_url_as_image_again");
}

TEST(ExternalPaintServerTests, ParsesEqualUrlsOnce) {
  const std::string paint = PaintUrl(Linear("red", "blue") +
                                     "<radialGradient id=\"other\"><stop stop-color=\"red\"/>"
                                     "</radialGradient>");
  std::string content;
  for (int i = 0; i < 8; ++i) {
    content += "<rect id=\"r" + std::to_string(i) + "\" y=\"" + std::to_string(4 * i) +
               "\" width=\"30\" height=\"3\" fill=\"" + paint + "\" stroke=\"" + paint + "\"/>";
  }
  SVGDocument document = Parse(Host(content));
  Draw(document);
  Get(document, "#r0").setAttribute("width", "20");
  Draw(document);
  EXPECT_EQ(CacheStats(document).parseAttempts, 1u);
  EXPECT_EQ(CacheStats(document).documents, 1u);
  EXPECT_EQ(LinearGradientCount(document), 1u);
}

/// Every frame looks up all gradients of a document, but the document is only admitted and prepared
/// again when it changes. An application can change it, because its parser returned it.
TEST(ExternalPaintServerTests, PreparesAnUnchangedDocumentOnce) {
  constexpr int kGradients = 16;
  std::string file;
  for (int i = 0; i < kGradients; ++i) {
    file += "<linearGradient id=\"g" + std::to_string(i) +
            "\" gradientTransform=\"rotate(20)\"><stop stop-color=\"red\"/>"
            "<stop offset=\"1\" stop-color=\"blue\"/></linearGradient>";
  }
  const auto rects = [](const std::function<std::string(const std::string&)>& paint, int width) {
    std::string result;
    for (int i = 0; i < kGradients; ++i) {
      result += "<rect y=\"" + std::to_string(2 * i) + "\" width=\"" +
                std::to_string(i == 0 ? width : 30) + "\" height=\"2\" fill=\"" +
                paint("g" + std::to_string(i)) + "\"/>";
    }
    return result;
  };
  const auto local = [](const std::string& id) { return "url(#" + id + ")"; };

  std::optional<SVGDocument> parsedDocument;
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&parsedDocument, family](
                                  const std::vector<uint8_t>& bytes,
                                  ParseWarningSink& warnings) -> std::optional<SVGDocumentHandle> {
    SVGDocument::Settings childSettings;
    childSettings.processingMode = ProcessingMode::SecureStatic;
    childSettings.resourceFamilyBudget = family;
    auto parsed =
        parser::SVGParser::ParseSVG(std::string(bytes.begin(), bytes.end()), warnings,
                                    parser::SVGParser::Options(), std::move(childSettings));
    if (parsed.hasError()) {
      return std::nullopt;
    }
    parsedDocument = parsed.result();
    return parsedDocument->handle();
  };
  SVGDocument document =
      Parse(Host(rects([&](const std::string& id) { return PaintUrl(file, id); }, 30)),
            std::move(settings));
  const auto preparations = [&]() {
    const DocumentReadAccess access = parsedDocument->readAccess();
    return access.registry().ctx().get<components::RenderTreeState>().counters.fullRebuilds;
  };
  const auto admissions = [&]() {
    const DocumentReadAccess access = document.readAccess();
    return access.registry().ctx().get<components::SubDocumentCache>().cachedDocumentAdmissions();
  };

  Draw(document);
  ASSERT_THAT(parsedDocument, Optional(_));
  EXPECT_EQ(LinearGradientCount(document), static_cast<size_t>(kGradients));
  // The first preparation can make the document larger, so the next frame may admit it again.
  Get(document, "rect").setAttribute("width", "29");
  Draw(document);
  const size_t admissionsBefore = admissions();
  EXPECT_THAT(admissionsBefore, Le(1u));
  for (const int width : {28, 27, 26}) {
    Get(document, "rect").setAttribute("width", std::to_string(width));
    ExpectDraws(document, file + rects(local, width), "unchanged_document");
  }
  EXPECT_EQ(admissions(), admissionsBefore);
  EXPECT_EQ(preparations(), 1u);

  Get(*parsedDocument, "#g0 > stop").setAttribute("stop-color", "lime");
  Get(document, "rect").setAttribute("width", "25");
  std::string changed = file;
  changed.replace(changed.find("red"), 3, "lime");
  ExpectDraws(document, changed + rects(local, 25), "changed_document");
  EXPECT_EQ(preparations(), 2u);
}

/// The walk over the document can be long, so neither more URLs nor more IDs may repeat it.
TEST(ExternalPaintServerTests, ChecksTheLimitsOnceInAFrameForAnyNumberOfUrls) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Without filters the walk has nothing to visit";
  }
  constexpr size_t kFilters = 200;
  std::string filters;
  for (size_t i = 0; i < kFilters; ++i) {
    filters += "<filter id=\"f" + std::to_string(i) + "\"><feOffset/></filter>";
  }
  const auto rects = [](const std::function<std::string(const std::string&)>& paint, int count) {
    std::string result;
    for (int i = 0; i < count; ++i) {
      result += "<rect width=\"9\" height=\"9\" fill=\"" + paint(std::to_string(i)) + "\"/>";
    }
    return result;
  };
  const std::string gradient = Linear("red", "blue");
  const struct {
    std::string_view label;
    std::function<std::string(const std::string& number)> paint;
    size_t documents;
  } cases[] = {
      {"broken_data",
       [](const std::string& number) {
         return "url(data:image/svg+xml;base64,!!!!" + number + "#g)";
       },
       0},
      {"broken_documents",
       [](const std::string& number) { return "url(data:image/svg+xml,%3Ca" + number + "#g)"; }, 0},
      {"ids_of_a_broken_url",
       [](const std::string& number) {
         return "url(data:image/svg+xml;base64,!!!!#g" + number + ")";
       },
       0},
      {"ids_of_a_document",
       [&](const std::string& number) { return PaintUrl(gradient, "g" + number); }, 1},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.label);
    SVGDocument one = Parse(Host(filters + rects(test.paint, 1)));
    SVGDocument many = Parse(Host(filters + rects(test.paint, 300)));
    const std::vector<size_t> expected = FamilyBindsPerFrame(one);
    EXPECT_THAT(expected, ElementsAre(1u, Le(1u), 0u));
    EXPECT_EQ(FamilyBindsPerFrame(many), expected);
    EXPECT_EQ(CacheStats(many).documents, test.documents);

    const DocumentReadAccess access = many.readAccess();
    EXPECT_EQ(access.registry().view<const components::ComputedFilterComponent>().size(), kFilters)
        << "The walk must have something to visit";
  }
}

TEST(ExternalPaintServerTests, UrlsPastTheDocumentLimitUseTheFallback) {
  constexpr int kColumns = 10;
  constexpr int kCount = 100;
  const auto cells = [](const std::function<std::string(int)>& paint) {
    std::string content;
    for (int i = 0; i < kCount; ++i) {
      content += "<rect x=\"" + std::to_string(3 * (i % kColumns)) + "\" y=\"" +
                 std::to_string(3 * (i / kColumns)) + "\" width=\"3\" height=\"3\" fill=\"" +
                 paint(i) + "\"/>";
    }
    return content;
  };
  SVGDocument document = Parse(Host(cells([](int i) {
    return PaintUrl("<desc>" + std::to_string(i) + "</desc>" + Linear("red", "red")) + " lime";
  })));
  ParseWarningSink warnings;
  Renderer renderer;
  renderer.draw(document, warnings);

  const components::SubDocumentCache::SecurityStats stats = CacheStats(document);
  using Stats = components::SubDocumentCache::SecurityStats;
  ASSERT_THAT(stats, AllOf(Field("rejected", &Stats::rejected, IsTrue()),
                           Field("documents", &Stats::documents,
                                 AllOf(Gt(0u), Lt(static_cast<size_t>(kCount))))));
  const std::string expected =
      Linear("red", "red") +
      cells([&](int i) { return static_cast<size_t>(i) < stats.documents ? "url(#g)" : "lime"; });
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(expected), "external_paint_limit",
                        PixelmatchIdentityParams());
  EXPECT_THAT(warnings.warnings(), SizeIs(1));

  Get(document, "rect").setAttribute("stroke", "none");
  renderer.draw(document, warnings);
  EXPECT_THAT(warnings.warnings(), SizeIs(1));
}

/// Shapes outside the canvas with gradients of so many documents that every further one is refused.
std::string DocumentsPastTheLimit() {
  constexpr int kCount = 70;
  std::string content;
  for (int i = 0; i < kCount; ++i) {
    content += "<rect x=\"-9\" width=\"3\" height=\"3\" fill=\"" +
               PaintUrl("<desc>" + std::to_string(i) + "</desc>" + Linear("red", "red")) + "\"/>";
  }
  return content;
}

/// A lime square behind a white mask that \p maskContent changes.
std::string MaskedSquare(std::string_view maskContent) {
  return "<mask id=\"hide\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"32\" "
         "height=\"32\">"
         "<rect width=\"32\" height=\"32\" fill=\"white\"/>" +
         std::string(maskContent) +
         "</mask><rect width=\"32\" height=\"32\" fill=\"lime\" mask=\"url(#hide)\"/>";
}

TEST(ExternalPaintServerTests, MaskShowsNothingIfALimitRefusedItsGradient) {
  const std::string black = Linear("black", "black");
  for (const PaintUse& use : PaintUses()) {
    SCOPED_TRACE(use.label);
    const std::string expected = black + MaskedSquare(use.content("url(#g)"));
    ExpectDifferentDrawing(expected, "", "mask_" + std::string(use.label));
    ExpectSameDrawing(MaskedSquare(use.content(PaintUrl(black))), expected,
                      "mask_" + std::string(use.label));

    ExpectSameDrawing(DocumentsPastTheLimit() + MaskedSquare(use.content(PaintUrl(black))), "",
                      "mask_refused_" + std::string(use.label));
  }
}

TEST(ExternalPaintServerTests, MaskDoesNotUseTheFallbackOfARefusedGradient) {
  const std::string paint = PaintUrl(Linear("black", "black")) + " white";
  ExpectSameDrawing(DocumentsPastTheLimit() +
                        MaskedSquare("<rect width=\"9\" height=\"32\" fill=\"" + paint + "\"/>"),
                    "", "mask_refused_with_fallback");
}

TEST(ExternalPaintServerTests, MaskLosesNothingToARefusedGradientThatNoOneSees) {
  const std::string paint = PaintUrl(Linear("black", "black"));
  for (const std::string_view attributes :
       {"fill-opacity=\"0\"", "opacity=\"0\"", "visibility=\"hidden\"", "x=\"40\""}) {
    SCOPED_TRACE(attributes);
    ExpectSameDrawing(
        DocumentsPastTheLimit() + MaskedSquare("<rect width=\"9\" height=\"9\" fill=\"" + paint +
                                               "\" " + std::string(attributes) + "/>"),
        "<rect width=\"32\" height=\"32\" fill=\"lime\"/>", "mask_refused_unseen");
  }
}

TEST(ExternalPaintServerTests, MaskUsesTheFallbackOfABrokenUrl) {
  const std::string broken = "url(data:image/svg+xml;base64,!!!!#g)";
  for (const std::string_view fallback : {"none", "black"}) {
    SCOPED_TRACE(fallback);
    const auto content = [](std::string_view paint) {
      return MaskedSquare("<rect width=\"9\" height=\"32\" fill=\"" + std::string(paint) + "\"/>");
    };
    ExpectSameDrawing(content(broken + " " + std::string(fallback)), content(fallback),
                      "mask_broken_url");
  }
}

TEST(ExternalPaintServerTests, MaskRecoversWhenTheRefusedGradientIsReplaced) {
  const std::string mask = MaskedSquare("<rect width=\"9\" height=\"32\" fill=\"" +
                                        PaintUrl(Linear("black", "black")) + "\"/>");
  SVGDocument document = Parse(Host("<g>" + DocumentsPastTheLimit() + "</g>" + mask));
  ExpectDraws(document, "", "mask_before_the_change");
  Get(document, "mask > rect + rect").setAttribute("fill", "black");
  ExpectDraws(document, MaskedSquare("<rect width=\"9\" height=\"32\"/>"), "mask_after_the_change");
}

TEST(ExternalPaintServerTests, WarnsOnceAboutABrokenUrl) {
  const std::string rect =
      "<rect width=\"9\" height=\"9\" fill=\"url(data:image/svg+xml;base64,!!!!#g)\"/>";
  SVGDocument document = Parse(Host(rect + rect + rect));
  ParseWarningSink warnings;
  Renderer renderer;
  renderer.draw(document, warnings);
  Get(document, "rect").setAttribute("width", "10");
  renderer.draw(document, warnings);
  EXPECT_THAT(warnings.warnings(), SizeIs(1));
}

TEST(ExternalPaintServerTests, ReportsTheUrlAsTheResolvedFill) {
  const std::string url = DataUrl(Svg("", Linear("red", "blue"))) + "#g";
  SVGDocument document =
      Parse(Host("<rect width=\"32\" height=\"32\" fill=\"url(" + url + ") lime\"/>"));
  if (kThreadingEnabled) {
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
  }
  Draw(document);
  EXPECT_THAT(Get(document, "rect").resolvedFillPaint(),
              Optional(PaintServer(PaintServer::ElementReference(
                  Reference(RcString(url)), css::Color(css::RGBA(0, 255, 0, 255))))));
}

TEST(ExternalPaintServerTests, DrawsADocumentThatOtherThreadsUse) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  const std::string gradient = Linear("red", "blue");
  const std::string content = "<rect width=\"32\" height=\"32\" fill=\"";
  SVGDocument document = Parse(Host(content + PaintUrl(gradient) + "\"/>"));
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  ExpectDraws(document, gradient + content + "url(#g)\"/>", "concurrent");
}

/// SVG 2 requires secure static mode for a document that a style property references.
TEST(ExternalPaintServerTests, RefusesAParserThatIsNotSecureStatic) {
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [family](
                                  const std::vector<uint8_t>& bytes,
                                  ParseWarningSink& warnings) -> std::optional<SVGDocumentHandle> {
    SVGDocument::Settings childSettings;
    childSettings.processingMode = ProcessingMode::SecureAnimated;
    childSettings.resourceFamilyBudget = family;
    auto parsed =
        parser::SVGParser::ParseSVG(std::string(bytes.begin(), bytes.end()), warnings,
                                    parser::SVGParser::Options(), std::move(childSettings));
    return parsed.hasError() ? std::nullopt : std::make_optional(parsed.result().handle());
  };
  SVGDocument document = Parse(Host("<rect width=\"32\" height=\"32\" fill=\"" +
                                    PaintUrl(Linear("red", "blue")) + " lime\"/>"),
                               std::move(settings));
  ParseWarningSink warnings;
  Renderer renderer;
  renderer.draw(document, warnings);
  CompareBitmapToBitmap(renderer.takeSnapshot(),
                        DrawHost("<rect width=\"32\" height=\"32\" fill=\"lime\"/>"),
                        "external_paint_not_secure", PixelmatchIdentityParams());
  EXPECT_THAT(warnings.warnings(), SizeIs(1));
}

/// Reads and changes \p document as an application can do in a callback. The render tree must be
/// complete then.
void UseDocumentInCallback(SVGDocument& document) {
  {
    const DocumentReadAccess access = document.readAccess();
    EXPECT_FALSE(access.registry().ctx().get<components::RenderTreeState>().needsFullRebuild);
  }
  const SVGElement shape = Get(document, "#shape");
  EXPECT_THAT(shape.getComputedStyle().fill.get(),
              Optional(Field(&PaintServer::value, VariantWith<PaintServer::ElementReference>(_))));
  EXPECT_EQ(shape.cast<SVGGraphicsElement>().getBBox(), Box2d::FromXYWH(0, 0, 32, 16));
  Get(document, "#other").setAttribute("width", "20");
  EXPECT_THAT(shape.getComputedStyle().stroke.get(),
              Optional(Field(&PaintServer::value, VariantWith<PaintServer::Solid>(_))));
}

/// A document without paint from other documents, which \ref UsePaint adds.
const std::string kCallbackContent =
    "<style>.changed rect { stroke: black }</style><g id=\"group\">"
    "<rect id=\"shape\" width=\"32\" height=\"16\"/><rect y=\"18\" width=\"32\" height=\"4\"/>"
    "<rect id=\"other\" y=\"24\" width=\"8\" height=\"6\"/></g>";

/// Paint the shape of \p document with \p paint, and change a class so that every style is computed
/// again in the next frame.
void UsePaint(SVGDocument& document, const std::string& paint) {
  Get(document, "#shape").setAttribute("fill", paint);
  Get(document, "#group").setAttribute("class", "changed");
}

/// Parse the content that an SVG parse callback of an application gets.
std::optional<SVGDocumentHandle> ParseForCallback(
    const std::vector<uint8_t>& bytes, ParseWarningSink& warnings,
    const std::shared_ptr<components::DocumentResourceFamilyBudget>& family,
    SVGDocument::SvgParseCallback nestedCallback = nullptr,
    const parser::SVGParser::Options& options = parser::SVGParser::Options()) {
  SVGDocument::Settings settings;
  settings.processingMode = ProcessingMode::SecureStatic;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = std::move(nestedCallback);
  auto parsed = parser::SVGParser::ParseSVG(std::string(bytes.begin(), bytes.end()), warnings,
                                            options, std::move(settings));
  return parsed.hasError() ? std::nullopt : std::make_optional(parsed.result().handle());
}

TEST(ExternalPaintServerTests, TheParserOfTheApplicationCanUseTheDocument) {
  const std::string gradient = Linear("red", "blue");
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument* host = nullptr;
  int calls = 0;
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    ++calls;
    UseDocumentInCallback(*host);
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document = Parse(Host(gradient + kCallbackContent), std::move(settings));
  host = &document;
  ExpectDraws(document, kCallbackContent, "parser_before");
  UsePaint(document, PaintUrl(gradient));

  SVGDocument expected = Parse(Host(gradient + kCallbackContent));
  UsePaint(expected, "url(#g)");
  Get(expected, "#other").setAttribute("width", "20");
  for (int frame = 0; frame < 2; ++frame) {
    CompareBitmapToBitmap(Draw(document), Draw(expected), "external_paint_parser_after",
                          PixelmatchIdentityParams());
  }
  EXPECT_EQ(calls, 1);
}

/// The parser of the application runs only while the document is not locked and its render tree is
/// not being built. The first frame is complete.
TEST(ExternalPaintServerTests, UsesTheParserOfTheApplicationWithoutTheLock) {
  const std::string gradient = Linear("red", "blue");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "concurrent " << (mode == ThreadingMode::ConcurrentDom));
    const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
    SVGDocument* host = nullptr;
    int calls = 0;
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = family;
    settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
      ++calls;
      EXPECT_FALSE(host->handle()->currentThreadHasAccess());
      UseDocumentInCallback(*host);
      return ParseForCallback(bytes, warnings, family);
    };
    SVGDocument document = Parse(Host(kCallbackContent), std::move(settings));
    document.setThreadingMode(mode);
    host = &document;
    UsePaint(document, PaintUrl(gradient) + " lime");

    SVGDocument expected = Parse(Host(gradient + kCallbackContent));
    UsePaint(expected, "url(#g)");
    Get(expected, "#other").setAttribute("width", "20");
    ParseWarningSink warnings;
    for (int frame = 0; frame < 3; ++frame) {
      Renderer renderer;
      renderer.draw(document, warnings);
      CompareBitmapToBitmap(renderer.takeSnapshot(), Draw(expected),
                            "external_paint_application_parser", PixelmatchIdentityParams());
    }
    EXPECT_EQ(calls, 1);
    EXPECT_THAT(warnings.warnings(), IsEmpty());
  }
}

/// A thread that keeps the document locked gets the fallback. The next frame without the lock calls
/// the parser.
TEST(ExternalPaintServerTests, ALockedDocumentWaitsForTheParserOfTheApplication) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  const std::string gradient = Linear("red", "blue");
  const std::string content = "<rect width=\"32\" height=\"32\" fill=\"";
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  int calls = 0;
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    ++calls;
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document =
      Parse(Host(content + PaintUrl(gradient) + " lime\"/>"), std::move(settings));
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  {
    const DocumentWriteAccess access = document.writeAccess();
    for (int frame = 0; frame < 2; ++frame) {
      ExpectDraws(document, content + "lime\"/>", "parser_locked");
    }
    EXPECT_EQ(calls, 0);
  }
  for (int frame = 0; frame < 2; ++frame) {
    ExpectDraws(document, gradient + content + "url(#g)\"/>", "parser_unlocked");
  }
  EXPECT_EQ(calls, 1);
}

/// A document that cannot be used is parsed once, and warned about once.
TEST(ExternalPaintServerTests, AsksTheParserOfTheApplicationOnceForAnUnusableDocument) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  const std::string content = "<rect width=\"32\" height=\"32\" fill=\"";
  for (const bool isParsed : {false, true}) {
    SCOPED_TRACE(testing::Message() << "is parsed " << isParsed);
    int calls = 0;
    SVGDocument::Settings settings;
    settings.svgParseCallback =
        [&](const std::vector<uint8_t>& bytes,
            ParseWarningSink& warnings) -> std::optional<SVGDocumentHandle> {
      ++calls;
      if (!isParsed) {
        warnings.add(ParseDiagnostic::Warning("Not parsed", FileOffset::Offset(0)));
        return std::nullopt;
      }
      // Not in secure static mode.
      return Parse(std::string(bytes.begin(), bytes.end())).handle();
    };
    SVGDocument document =
        Parse(Host(content + PaintUrl(Linear("red", "blue")) + " lime\"/>"), std::move(settings));
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    ParseWarningSink warnings;
    for (int frame = 0; frame < 3; ++frame) {
      Renderer renderer;
      renderer.draw(document, warnings);
      CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(content + "lime\"/>"),
                            "external_paint_parser_unusable", PixelmatchIdentityParams());
    }
    EXPECT_EQ(calls, 1);
    EXPECT_THAT(warnings.warnings(), SizeIs(1));
  }
}

/// The document that the parser of the application returned has such a parser too. It reads an
/// image while neither document is locked, and never under a lock that the caller of the drawing
/// holds.
TEST(ExternalPaintServerTests, TheParserOfAnotherDocumentRunsWithoutTheLocks) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  const auto image = [](std::string_view color) {
    return DataUrl(Svg("", "<rect width=\"9\" height=\"9\" fill=\"" + std::string(color) + "\"/>"));
  };
  const std::string gradient = Linear("red", "blue");
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument* host = nullptr;
  std::optional<SVGDocument> kept;
  int imageCalls = 0;
  const SVGDocument::SvgParseCallback parseImage = [&](const std::vector<uint8_t>& bytes,
                                                       ParseWarningSink& warnings) {
    ++imageCalls;
    EXPECT_FALSE(host->handle()->currentThreadHasAccess());
    EXPECT_FALSE(kept->handle()->currentThreadHasAccess());
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    auto document = ParseForCallback(bytes, warnings, family, parseImage);
    if (document) {
      kept.emplace(SVGDocument::CreateFromHandle(*document));
      kept->setThreadingMode(ThreadingMode::ConcurrentDom);
    }
    return document;
  };
  SVGDocument document = Parse(Host(kCallbackContent), std::move(settings));
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  host = &document;
  Get(document, "#shape")
      .setAttribute("fill", PaintUrl(gradient + "<image id=\"i\" width=\"9\" height=\"9\" href=\"" +
                                     image("red") + "\"/>"));
  const auto expectShape = [&](std::string_view startColor, std::string_view label) {
    SVGDocument expected = Parse(Host(Linear(startColor, "blue") + kCallbackContent));
    Get(expected, "#shape").setAttribute("fill", "url(#g)");
    CompareBitmapToBitmap(Draw(document), Draw(expected), "external_paint_" + std::string(label),
                          PixelmatchIdentityParams());
  };
  for (int frame = 0; frame < 2; ++frame) {
    expectShape("red", "nested_parser");
  }
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(imageCalls, 1);

  Get(*kept, "#g > stop").setAttribute("stop-color", "lime");
  Get(*kept, "#i").setAttribute("href", image("lime"));
  // An edit of the other document is drawn with the next change of this one.
  Get(document, "#shape").setAttribute("class", "first");
  {
    const DocumentWriteAccess access = document.writeAccess();
    expectShape("red", "nested_parser_locked");
  }
  EXPECT_EQ(imageCalls, 1);
  Get(document, "#shape").setAttribute("class", "second");
  for (int frame = 0; frame < 2; ++frame) {
    expectShape("lime", "nested_parser_unlocked");
  }
  EXPECT_EQ(imageCalls, 2);
}

/// The application keeps the document that its parser returned, and adds an image to it. That
/// document has a parser of the application too, which reads the image.
TEST(ExternalPaintServerTests, TheParserOfAChangedDocumentCanUseTheDocument) {
  const std::string gradient = Linear("red", "blue");
  const std::string changedGradient = Linear("lime", "blue");
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument* host = nullptr;
  std::optional<SVGDocument> kept;
  int imageCalls = 0;
  const SVGDocument::SvgParseCallback parseImage = [&](const std::vector<uint8_t>& bytes,
                                                       ParseWarningSink& warnings) {
    ++imageCalls;
    UseDocumentInCallback(*host);
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    auto document = ParseForCallback(bytes, warnings, family, parseImage);
    if (document) {
      kept.emplace(SVGDocument::CreateFromHandle(*document));
    }
    return document;
  };
  SVGDocument document = Parse(Host(gradient + kCallbackContent), std::move(settings));
  host = &document;
  Get(document, "#shape")
      .setAttribute("fill", PaintUrl(gradient + "<image id=\"i\" width=\"9\" height=\"9\"/>"));
  SVGDocument expected = Parse(Host(gradient + kCallbackContent));
  Get(expected, "#shape").setAttribute("fill", "url(#g)");
  CompareBitmapToBitmap(Draw(document), Draw(expected), "external_paint_kept_before",
                        PixelmatchIdentityParams());
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(imageCalls, 0);

  Get(*kept, "#g > stop").setAttribute("stop-color", "lime");
  Get(*kept, "#i").setAttribute("href", DataUrl(Svg("", "<rect width=\"9\" height=\"9\"/>")));
  Get(document, "#group").setAttribute("class", "changed");

  SVGDocument changed = Parse(Host(changedGradient + kCallbackContent));
  UsePaint(changed, "url(#g)");
  Get(changed, "#other").setAttribute("width", "20");
  for (int frame = 0; frame < 2; ++frame) {
    CompareBitmapToBitmap(Draw(document), Draw(changed), "external_paint_kept_after",
                          PixelmatchIdentityParams());
  }
  EXPECT_EQ(imageCalls, 1);
}

/// The document from the parser of the application can lose its style sheet to a limit, also by an
/// edit after it was drawn. It is prepared after the pass that finds this. A mask that paints with
/// it must still not show what the gradient could have hidden.
TEST(ExternalPaintServerTests, AMaskHidesItsElementIfTheApplicationsDocumentLostAStyleSheet) {
  const auto file = [](std::string_view parts) {
    return PaintUrl(
        "<style>stop { stop-color: black }" + std::string(parts) +
        "</style><linearGradient id=\"g\"><stop stop-color=\"white\"/></linearGradient>");
  };
  const auto masked = [](const std::string& content) {
    return Host(
        "<mask id=\"m\" maskUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\">"
        "<rect width=\"32\" height=\"32\" fill=\"white\"/>" +
        content + "</mask><rect width=\"32\" height=\"32\" mask=\"url(#m)\"/>");
  };
  const std::string wholeFile = file("<![CDATA[ ]]>");
  const std::string lostFile = file("<![CDATA[ ]]><!-- --><![CDATA[ ]]>");
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 2;

  std::vector<std::pair<std::string, std::string>> uses = {
      {"<path d=\"M16 0H32V32H16Z\" fill=\"", "\"/>"}};
  if (ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    uses.emplace_back("<text x=\"12\" y=\"24\" font-size=\"20\"><tspan fill=\"",
                      "\">A</tspan></text>");
  }
  for (const auto& [before, after] : uses) {
    SCOPED_TRACE(before);
    const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
    SVGDocument* host = nullptr;
    std::optional<SVGDocument> kept;
    const SVGDocument::SvgParseCallback parse = [&](const std::vector<uint8_t>& bytes,
                                                    ParseWarningSink& warnings) {
      {
        const DocumentReadAccess access = host->readAccess();
        EXPECT_FALSE(access.registry().ctx().get<components::RenderTreeState>().needsFullRebuild);
      }
      auto document = ParseForCallback(bytes, warnings, family, nullptr, options);
      if (document) {
        kept.emplace(SVGDocument::CreateFromHandle(*document));
      }
      return document;
    };
    const auto parseHost = [&](const std::string& paint) {
      SVGDocument::Settings settings;
      settings.resourceFamilyBudget = family;
      settings.svgParseCallback = parse;
      return Parse(masked(before + paint + after), std::move(settings));
    };
    const auto expectFrames = [](SVGDocument& document, const RendererBitmap& expected,
                                 std::string_view label) {
      for (int frame = 0; frame < 2; ++frame) {
        CompareBitmapToBitmap(Draw(document), expected, "external_paint_" + std::string(label),
                              PixelmatchIdentityParams());
      }
    };
    SVGDocument builtIn = Parse(masked(before + wholeFile + after));
    const RendererBitmap whole = Draw(builtIn);
    const RendererBitmap hidden = DrawHost("");

    SVGDocument lost = parseHost(lostFile);
    host = &lost;
    expectFrames(lost, hidden, "lost_when_parsed");

    SVGDocument document = parseHost(wholeFile);
    host = &document;
    expectFrames(document, whole, "before_the_edit");
    ASSERT_TRUE(kept.has_value());
    xml::XMLDocument tree = kept->xmlDocument();
    xml::XMLNode style = *xml::XMLNode::TryCast(Get(*kept, "style").entityHandle());
    const xml::XMLNode part = xml::XMLNode::CreateDataNode(tree, " ");
    style.appendChild(part);
    // An edit of the other document is drawn with the next change of this one.
    Get(document, "#m").setAttribute("class", "edited");
    expectFrames(document, hidden, "lost_by_an_edit");
    style.removeChild(part);
    Get(document, "#m").setAttribute("class", "edited-back");
    expectFrames(document, whole, "edited_back");
  }
}

/// A font provider that runs \p onQuery when the family `Queried` is looked up, and has no fonts.
/// It is installed for every document that is created while it exists, and must outlive them.
class QueriedFontProvider final : public FontFamilyProvider {
public:
  explicit QueriedFontProvider(std::function<void()> onQuery)
      : onQuery_(std::move(onQuery)), previous_(FontManager::DefaultFontProvider()) {
    FontManager::SetDefaultFontProvider(this);
  }
  ~QueriedFontProvider() override { FontManager::SetDefaultFontProvider(previous_); }

  QueriedFontProvider(const QueriedFontProvider&) = delete;
  QueriedFontProvider& operator=(const QueriedFontProvider&) = delete;

  std::vector<FontFamilyInfo> families() const override { return {}; }

  bool hasFamily(std::string_view family) const override {
    if (family == "Queried") {
      onQuery_();
    }
    return false;
  }

  std::vector<uint8_t> loadFamilyData(std::string_view, const FontFaceRequest&) const override {
    return {};
  }

private:
  std::function<void()> onQuery_;
  const FontFamilyProvider* previous_;
};

/// A change of the media settings restyles the document that the parser of the application
/// returned. That runs code of the application, here a font provider, and must not happen inside a
/// pass.
TEST(ExternalPaintServerTests, AMediaChangePreparesTheDocumentOutsideThePass) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    GTEST_SKIP() << "Font metrics are not available";
  }
  SVGDocument* host = nullptr;
  int queries = 0;
  const QueriedFontProvider provider([&] {
    if (host != nullptr) {
      ++queries;
      UseDocumentInCallback(*std::exchange(host, nullptr));
    }
  });
  const std::string file =
      "<style>@media (prefers-color-scheme: dark) { stop { stop-color: lime } "
      "linearGradient, stop { font-family: Queried } stop { font-size: 2ex } }</style>" +
      Linear("red", "blue");
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document = Parse(Host(kCallbackContent), std::move(settings));
  UsePaint(document, PaintUrl(file));
  SVGDocument light = Parse(Host(Linear("red", "blue") + kCallbackContent));
  UsePaint(light, "url(#g)");
  CompareBitmapToBitmap(Draw(document), Draw(light), "external_paint_media_light",
                        PixelmatchIdentityParams());

  host = &document;
  document.setMediaSettings(css::MediaSettings{.colorScheme = css::ColorScheme::Dark});
  SVGDocument dark = Parse(Host(Linear("lime", "lime") + kCallbackContent));
  UsePaint(dark, "url(#g)");
  Get(dark, "#other").setAttribute("width", "20");
  for (int frame = 0; frame < 2; ++frame) {
    CompareBitmapToBitmap(Draw(document), Draw(dark), "external_paint_media_dark",
                          PixelmatchIdentityParams());
  }
  EXPECT_EQ(queries, 1);
}

/// An edit in the parser makes the next pass compute everything again. Its warnings are the same.
TEST(ExternalPaintServerTests, ARepeatedPassRepeatsNoWarning) {
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument* host = nullptr;
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    Get(*host, "#other").remove();
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document =
      Parse(Host("<use href=\"#missing\"/>" + kCallbackContent), std::move(settings));
  host = &document;
  Get(document, "#shape").setAttribute("fill", PaintUrl(Linear("red", "blue")));
  ParseWarningSink warnings;
  Renderer renderer;
  renderer.draw(document, warnings);
  EXPECT_THAT(warnings.warnings(),
              ElementsAre(Field(&ParseDiagnostic::reason, HasSubstr("'#missing'"))));
  const DocumentReadAccess access = document.readAccess();
  EXPECT_GE(access.registry().ctx().get<components::RenderTreeState>().counters.fullRebuilds, 2u)
      << "Without a second computation, no warning can be repeated.";
}

/// The warnings that a repeated pass gives again need no room in the sink of the caller.
TEST(ExternalPaintServerTests, ARepeatedPassNeedsNoRoomForItsWarnings) {
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  const std::string content =
      "<use href=\"#missing\"/>" + kCallbackContent + "<use id=\"second\" href=\"#shape\"/>";
  for (const std::size_t room : {1u, 2u}) {
    SCOPED_TRACE(testing::Message() << "room for " << room);
    SVGDocument* host = nullptr;
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = family;
    settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
      Get(*host, "#other").remove();
      if (room == 2) {
        Get(*host, "#second").setAttribute("href", "#alsoMissing");
      }
      return ParseForCallback(bytes, warnings, family);
    };
    SVGDocument document = Parse(Host(content), std::move(settings));
    host = &document;
    Get(document, "#shape").setAttribute("fill", PaintUrl(Linear("red", "blue")));
    ParseWarningSink warnings =
        ParseWarningSink::Bounded(room, ParseWarningSink::kMaximumWarningBytes);
    Renderer renderer;
    renderer.draw(document, warnings);
    if (room == 1) {
      EXPECT_THAT(warnings.warnings(),
                  ElementsAre(Field(&ParseDiagnostic::reason, HasSubstr("'#missing'"))));
    } else {
      EXPECT_THAT(warnings.warnings(),
                  ElementsAre(Field(&ParseDiagnostic::reason, HasSubstr("'#missing'")),
                              Field(&ParseDiagnostic::reason, HasSubstr("'#alsoMissing'"))));
    }
    EXPECT_FALSE(warnings.resourceLimitExceeded());
  }
}

/// The same if the document is prepared a second time because it was locked the first time.
TEST(ExternalPaintServerTests, ASecondPreparationRepeatsNoWarning) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  for (const std::size_t room : {1u, 2u}) {
    SCOPED_TRACE(testing::Message() << "room for " << room);
    const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
    SVGDocument* host = nullptr;
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = family;
    settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
      Get(*host, "#other").remove();
      return ParseForCallback(bytes, warnings, family);
    };
    SVGDocument document =
        Parse(Host("<use href=\"#missing\"/>" + kCallbackContent), std::move(settings));
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    host = &document;
    Get(document, "#shape").setAttribute("fill", PaintUrl(Linear("red", "blue")));
    ParseWarningSink warnings =
        ParseWarningSink::Bounded(room, ParseWarningSink::kMaximumWarningBytes);
    Renderer renderer;
    renderer.draw(document, warnings);
    EXPECT_THAT(warnings.warnings(),
                ElementsAre(Field(&ParseDiagnostic::reason, HasSubstr("'#missing'"))));
    EXPECT_FALSE(warnings.resourceLimitExceeded());
    const DocumentReadAccess access = document.readAccess();
    EXPECT_GE(access.registry().ctx().get<components::RenderTreeState>().counters.fullRebuilds, 2u)
        << "Without a second computation, no warning can be repeated.";
  }
}

/// A pass that is repeated is not drawn, so its style work does not count toward the limit of a
/// frame. The text of the `<use>` is styled in each pass.
TEST(ExternalPaintServerTests, ARepeatedPassCountsItsStyleWorkOnce) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    GTEST_SKIP() << "Text is not available";
  }
  const std::string gradient = Linear("red", "blue");
  const std::string source = Host("<style>text::first-letter { fill: url(#g) }</style>" + gradient +
                                  "<defs><text id=\"t\" y=\"20\">Ab</text></defs><use href=\"#t\"/>"
                                  "<rect width=\"9\" height=\"9\" fill=\"" +
                                  PaintUrl(gradient) + "\"/>");
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  int calls = 0;
  const auto prepare = [&](bool hasOwnParser, components::StyleResourceBudget& budget) {
    SVGDocument::Settings settings;
    if (hasOwnParser) {
      settings.resourceFamilyBudget = family;
      settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes,
                                      ParseWarningSink& warnings) {
        ++calls;
        return ParseForCallback(bytes, warnings, family);
      };
    }
    SVGDocument document = Parse(source, std::move(settings));
    Registry& registry = document.registry();
    const components::StyleResourceBudget::OwnerScope owner(budget);
    const components::StyleResourceBudget::ActiveRegistryScope active(budget, registry);
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    components::RenderingContext(registry).instantiateRenderTree(false, warnings);
  };

  components::StyleResourceBudget onePass;
  prepare(/*hasOwnParser=*/false, onePass);
  ASSERT_GT(onePass.declarationByteWork(), 0u);

  components::StyleResourceBudget::Limits limits;
  limits.declarationByteWork = onePass.declarationByteWork();
  components::StyleResourceBudget twoPasses(limits);
  prepare(/*hasOwnParser=*/true, twoPasses);
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(twoPasses.rejected());
  EXPECT_THAT(twoPasses.declarationByteWork(), AllOf(Gt(0u), Le(onePass.declarationByteWork())));
}

/// A parser of the application can change the paint each time it is called, so that another
/// document is needed. The drawing ends, and the next one goes on from there.
TEST(ExternalPaintServerTests, ADrawingEndsIfEachParseNeedsAnotherDocument) {
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument* host = nullptr;
  int calls = 0;
  const auto paint = [](int index) {
    return PaintUrl(Linear("red", "blue", "x1=\"0." + std::to_string(100 + index) + "\""));
  };
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    ++calls;
    Get(*host, "#shape").setAttribute("fill", paint(calls));
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document = Parse(Host(kCallbackContent), std::move(settings));
  host = &document;
  Get(document, "#shape").setAttribute("fill", paint(0));
  Draw(document);
  EXPECT_THAT(calls, AllOf(Gt(1), Lt(20)));
  const int callsBefore = calls;
  Draw(document);
  EXPECT_THAT(calls - callsBefore, AllOf(Gt(0), Lt(20)));
}

/// The elements that an `<feImage>` draws get their paint before the drawing starts.
TEST(ExternalPaintServerTests, FeImageDrawsPaintFromTheParserOfTheApplication) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const auto content = [](std::string_view paint) {
    return "<defs><rect id=\"s\" x=\"2\" y=\"2\" width=\"12\" height=\"20\" fill=\"" +
           std::string(paint) +
           "\"/></defs><filter id=\"f\" filterUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\">"
           "<feImage href=\"#s\"/></filter><rect width=\"32\" height=\"32\" filter=\"url(#f)\"/>";
  };
  const std::string gradient = Linear("red", "blue");
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  int calls = 0;
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    ++calls;
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document = Parse(Host(content(PaintUrl(gradient) + " lime")), std::move(settings));
  for (int frame = 0; frame < 2; ++frame) {
    ExpectDraws(document, gradient + content("url(#g)"), "parser_fe_image");
  }
  EXPECT_EQ(calls, 1);
}

/// Documents in which only the drawing of a filter reaches an element with the paint \p paint,
/// through a `<use>` or another reference.
std::vector<std::pair<std::string, std::string>> FeImageUses(const std::string& paint) {
  const std::string shape = "x=\"2\" y=\"2\" width=\"12\" height=\"20\"";
  const std::string painted = "<rect id=\"r\" " + shape + " fill=\"" + paint + "\"/>";
  const std::string filter =
      "<filter id=\"f\" filterUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\">"
      "<feImage href=\"#s\"/></filter><rect width=\"32\" height=\"32\" filter=\"url(#f)\"/>";
  const auto with = [&](const std::string& definitions) {
    return "<defs>" + definitions + "</defs>" + filter;
  };
  const std::string square = " width=\"32\" height=\"32\"";
  const std::string usesSymbol = "<use href=\"#y\"/>";
  std::vector<std::pair<std::string, std::string>> result = {
      {"in_group", with(painted + "<g id=\"s\"><use href=\"#r\" x=\"4\"/></g>")},
      {"target", with(painted + "<use id=\"s\" href=\"#r\" x=\"4\"/>")},
      {"use_of_use",
       with(painted +
            "<g id=\"u\"><use href=\"#r\" x=\"4\"/></g><g id=\"s\"><use href=\"#u\"/></g>")},
      {"inherited", with("<rect id=\"r\" " + shape + "/><g id=\"s\"><use href=\"#r\" stroke=\"" +
                         paint + "\" stroke-width=\"4\"/></g>")},
      {"symbol",
       with("<symbol id=\"y\">" + painted + "</symbol><g id=\"s\"><use href=\"#y\"/></g>")},
      {"hidden_symbol", with("<symbol id=\"y\" display=\"none\">" + painted +
                             "</symbol><g id=\"s\">" + usesSymbol + "</g>")},
      {"symbol_in_target",
       with("<g id=\"s\"><symbol id=\"y\">" + painted + "</symbol>" + usesSymbol + "</g>")},
      {"nested_svg", with("<svg id=\"n\" width=\"20\" height=\"24\">" + painted +
                          "</svg><g id=\"s\"><use href=\"#n\"/></g>")},
      {"switch", with(painted + "<switch id=\"s\"><g systemLanguage=\"xx\"/><use href=\"#r\"/>"
                                "<circle r=\"9\"/></switch>")},
      {"circle", with("<g id=\"s\">" + painted + "<use href=\"#s\"/></g>")},
      {"mask", with("<mask id=\"m\" maskUnits=\"userSpaceOnUse\"" + square + ">" + painted +
                    "</mask><rect id=\"s\"" + square + " mask=\"url(#m)\"/>")},
      {"second_mask",
       with("<mask id=\"all\" maskUnits=\"userSpaceOnUse\"" + square + "><rect" + square +
            " fill=\"white\"/></mask><mask id=\"m\" maskUnits=\"userSpaceOnUse\"" + square + ">" +
            painted + "</mask><rect id=\"s\"" + square +
            " style=\"mask-image: url(#all), url(#m); mask-composite: intersect\"/>")},
      {"pattern",
       with("<pattern id=\"p\" display=\"none\" patternUnits=\"userSpaceOnUse\"" + square + ">" +
            painted + "</pattern><rect id=\"s\"" + square + " fill=\"url(#p)\"/>")},
      {"pattern_template",
       with("<pattern id=\"q\">" + painted +
            "</pattern><pattern id=\"p\" href=\"#q\" patternUnits=\"userSpaceOnUse\"" + square +
            "/><rect id=\"s\"" + square + " fill=\"url(#p)\"/>")},
      {"marker", with("<marker id=\"k\" markerUnits=\"userSpaceOnUse\" markerWidth=\"32\" "
                      "markerHeight=\"32\">" +
                      painted + "</marker><path id=\"s\" d=\"M0 0H9\" marker-start=\"url(#k)\"/>")},
  };
  if (ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    result.emplace_back("first_letter",
                        "<style>text::first-letter { fill: " + paint + " }</style>" +
                            with("<text id=\"s\" x=\"2\" y=\"26\" font-size=\"28\">A</text>"));
  }
  return result;
}

/// The same for what such an element refers to.
TEST(ExternalPaintServerTests, FeImageDrawsAUseWithPaintFromTheParserOfTheApplication) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const std::string gradient = Linear("red", "blue");
  const auto uses = FeImageUses(PaintUrl(gradient) + " lime");
  const auto expected = FeImageUses("url(#g)");
  for (std::size_t i = 0; i < uses.size(); ++i) {
    SCOPED_TRACE(uses[i].first);
    const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
    int calls = 0;
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = family;
    settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
      ++calls;
      return ParseForCallback(bytes, warnings, family);
    };
    SVGDocument document = Parse(Host(uses[i].second), std::move(settings));
    for (int frame = 0; frame < 3; ++frame) {
      ExpectDraws(document, gradient + expected[i].second, "parser_fe_image_" + uses[i].first);
    }
    EXPECT_EQ(calls, 1);
  }
}

/// A filter that no drawn element uses needs no paint, so it calls no parser and uses up no limit.
/// A filter can also be reached through an element that another `<feImage>` draws, or in a list.
TEST(ExternalPaintServerTests, OnlyAUsedFilterNeedsThePaintOfItsFeImage) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const auto content = [](std::string_view paint) {
    const auto filter = [](std::string_view id, std::string_view target) {
      return "<filter id=\"" + std::string(id) +
             "\" filterUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\"><feImage href=\"#" +
             std::string(target) + "\"/></filter>";
    };
    return "<defs><rect id=\"s\" x=\"2\" y=\"2\" width=\"12\" height=\"20\" fill=\"" +
           std::string(paint) +
           "\"/><g id=\"nested\"><rect width=\"32\" height=\"32\" filter=\"url(#f)\"/></g></defs>" +
           filter("f", "s") + filter("outer", "nested") + filter("masked", "byMask") +
           filter("patterned", "byPattern") +
           "<mask id=\"m\" maskUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\"><rect "
           "width=\"32\" "
           "height=\"32\" filter=\"url(#f)\"/></mask><pattern id=\"p\" "
           "patternUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\"><rect width=\"32\" "
           "height=\"32\" filter=\"url(#f)\"/></pattern><defs><rect id=\"byMask\" width=\"32\" "
           "height=\"32\" mask=\"url(#m)\"/><rect id=\"byPattern\" width=\"32\" height=\"32\" "
           "fill=\"url(#p)\"/></defs>"
           "<rect width=\"32\" height=\"32\" display=\"none\" filter=\"url(#f)\"/>"
           "<rect id=\"user\" width=\"32\" height=\"32\" fill=\"lime\"/>";
  };
  const std::string gradient = Linear("red", "blue");
  for (const std::string_view use : {"url(#f)", "url(#outer)", "url(#masked)", "url(#patterned)",
                                     "opacity(1) url(#f)", "url(#outer) opacity(1)"}) {
    SCOPED_TRACE(use);
    const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
    int calls = 0;
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = family;
    settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
      ++calls;
      return ParseForCallback(bytes, warnings, family);
    };
    SVGDocument document = Parse(Host(content(PaintUrl(gradient))), std::move(settings));
    SVGDocument expected = Parse(Host(gradient + content("url(#g)")));
    CompareBitmapToBitmap(Draw(document), Draw(expected), "fe_image_unused",
                          PixelmatchIdentityParams());
    EXPECT_EQ(calls, 0);

    Get(document, "#user").setAttribute("filter", use);
    Get(expected, "#user").setAttribute("filter", use);
    for (int frame = 0; frame < 2; ++frame) {
      CompareBitmapToBitmap(Draw(document), Draw(expected), "fe_image_used",
                            PixelmatchIdentityParams());
    }
    EXPECT_EQ(calls, 1);
  }
}

/// A filter on a `<mask>` has no effect, so it needs no paint.
TEST(ExternalPaintServerTests, TheFilterOfAMaskThatFeImageDrawsNeedsNoPaint) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const std::string size = " width=\"32\" height=\"32\"";
  const std::string space = "Units=\"userSpaceOnUse\"" + size;
  const auto content = [&](std::string_view maskFilter) {
    return "<defs><rect id=\"painted\"" + size + " fill=\"" + PaintUrl(Linear("red", "blue")) +
           "\"/><mask id=\"m\" mask" + space + std::string(maskFilter) +
           "><rect width=\"12\" height=\"20\" fill=\"white\"/></mask><rect id=\"masked\"" + size +
           " fill=\"lime\" mask=\"url(#m)\"/></defs><filter id=\"inner\" filter" + space +
           "><feImage href=\"#painted\"/></filter><filter id=\"outer\" filter" + space +
           "><feImage href=\"#masked\"/></filter><rect" + size + " filter=\"url(#outer)\"/>";
  };
  const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  int calls = 0;
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
    ++calls;
    return ParseForCallback(bytes, warnings, family);
  };
  SVGDocument document = Parse(Host(content(" filter=\"url(#inner)\"")), std::move(settings));
  ExpectDraws(document, content(""), "fe_image_filter_of_mask");
  EXPECT_EQ(calls, 0);
}

/// `feImage` draws its element after the render tree is complete, unless the element is in the
/// tree itself.
TEST(ExternalPaintServerTests, ReachesAnElementThatFeImageDraws) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const std::string redBlue = Linear("red", "blue");
  const std::string limeBlack = Linear("lime", "black", "gradientTransform=\"rotate(45)\"");
  for (const bool inTree : {false, true}) {
    SCOPED_TRACE(testing::Message() << "in the render tree " << inTree);
    const auto content = [inTree](std::string_view paint, std::string_view width) {
      const std::string shape =
          "<rect id=\"s\" x=\"2\" y=\"2\" width=\"12\" height=\"20\" fill=\"" + std::string(paint) +
          "\"/>";
      // The white cover leaves only the drawing of the filter to see.
      return (inTree ? shape : "<defs>" + shape + "</defs>") +
             "<rect width=\"32\" height=\"24\" fill=\"white\"/>"
             "<filter id=\"f\" filterUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\">"
             "<feImage href=\"#s\"/></filter>"
             "<rect width=\"32\" height=\"32\" filter=\"url(#f)\"/>"
             "<rect id=\"other\" y=\"26\" width=\"" +
             std::string(width) + "\" height=\"4\" fill=\"purple\"/>";
    };
    ExpectDifferentDrawing(redBlue + content("url(#g)", "8"), content("none", "8"), "fe_image");

    SVGDocument document = Parse(Host(content(PaintUrl(redBlue), "8")));
    ExpectDraws(document, redBlue + content("url(#g)", "8"), "fe_image");
    EXPECT_EQ(LinearGradientCount(document), 1u);
    Get(document, "#other").setAttribute("width", "20");
    ExpectDraws(document, redBlue + content("url(#g)", "20"), "fe_image_unrelated_change");
    ExpectDraws(document, redBlue + content("url(#g)", "20"), "fe_image_no_change");
    EXPECT_EQ(LinearGradientCount(document), 1u);
    Get(document, "#s").setAttribute("fill", PaintUrl(limeBlack));
    ExpectDraws(document, limeBlack + content("url(#g)", "20"), "fe_image_new_fill");
    EXPECT_EQ(LinearGradientCount(document), 1u);
  }
}

/// A layer that the compositor keeps between frames is drawn again when its gradient changes.
TEST(ExternalPaintServerTests, ChangesReachARetainedLayer) {
  const std::string redBlue = Linear("red", "blue");
  const std::string limeBlack = Linear("lime", "black");
  const auto content = [](std::string_view paint) {
    return "<rect id=\"r\" x=\"4\" y=\"4\" width=\"24\" height=\"24\" filter=\"blur(0.5px)\" "
           "fill=\"" +
           std::string(paint) + "\"/>";
  };
  SVGDocument document = Parse(Host(content(PaintUrl(redBlue))));
  Renderer renderer;
  compositor::CompositorController compositor(document, renderer);
  const auto renderFrame = [&]() {
    compositor.renderFrame(RenderViewport{.size = Vector2d(document.canvasSize())});
  };
  renderFrame();
  compositor.promoteEntity(Get(document, "#r").entityHandle().entity());
  renderFrame();
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(redBlue + content("url(#g)")),
                        "external_paint_layer", PixelmatchIdentityParams());

  Get(document, "#r").setAttribute("fill", PaintUrl(limeBlack));
  renderFrame();
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(limeBlack + content("url(#g)")),
                        "external_paint_layer_changed", PixelmatchIdentityParams());
}

/// The resources of \p document, whose loader or processing mode an application can change.
void ChangeResources(SVGDocument& document,
                     const std::function<void(components::ResourceManagerContext&)>& change) {
  const DocumentWriteAccess access = document.writeAccess();
  change(access.registry().ctx().get<components::ResourceManagerContext>());
}

/// Give \p document a new loader, as an application does when it has new files.
void SetFiles(SVGDocument& document, const std::shared_ptr<FileServer>& server) {
  ChangeResources(document, [&](components::ResourceManagerContext& resources) {
    resources.setResourceLoader(std::make_unique<RecordingLoader>(server));
  });
}

std::shared_ptr<FileServer> ServerWith(std::map<std::string, std::string, std::less<>> files) {
  auto server = std::make_shared<FileServer>();
  server->files = std::move(files);
  return server;
}

/// Draws \p document and returns the warnings of that.
std::vector<std::string> WarningsOfDraw(SVGDocument& document) {
  ParseWarningSink warnings;
  Renderer renderer;
  renderer.draw(document, warnings);
  std::vector<std::string> result;
  for (const ParseDiagnostic& warning : warnings.warnings()) {
    result.emplace_back(warning.reason);
  }
  return result;
}

/// A lime rectangle if its gradient cannot be used. `paint.svg` is the file of most tests.
const std::string kFileRect = "<rect width=\"32\" height=\"32\" fill=\"url(paint.svg#g) lime\"/>";
const std::string kLocalRect = "<rect width=\"32\" height=\"32\" fill=\"url(#g) lime\"/>";
const std::string kFallbackRect = "<rect width=\"32\" height=\"32\" fill=\"lime\"/>";

TEST(ExternalPaintServerFileTests, PaintsLikeAGradientInTheDocument) {
  const std::string gradient = Linear("red", "blue", "gradientTransform=\"rotate(30)\"");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    for (const PaintUse& use : PaintUses()) {
      const std::string label =
          std::string(use.label) + (mode == ThreadingMode::ConcurrentDom ? "_concurrent" : "");
      SCOPED_TRACE(label);
      const std::string expected = gradient + use.content("url(#g)");
      ExpectDifferentDrawing(expected, use.content("lime"), "file_" + label);

      const auto server = ServerWith({{"lib/paint.svg", Svg("", gradient)}});
      SVGDocument document =
          ParseWithFiles(Host(use.content("url('lib/paint.svg#g') lime")), server);
      document.setThreadingMode(mode);
      server->onRequest = [&document] {
        EXPECT_FALSE(document.handle()->currentThreadHasWriteAccess());
      };
      for (int frame = 0; frame < 3; ++frame) {
        ExpectDraws(document, expected, "file_" + label);
        EXPECT_EQ(LinearGradientCount(document), 1u);
      }
      EXPECT_THAT(server->requests, ElementsAre("lib/paint.svg"));
    }
  }
}

/// The loader and the parser of the application both run without the lock, and the first frame is
/// complete.
TEST(ExternalPaintServerFileTests, UsesTheParserOfTheApplicationWithoutTheLock) {
  const std::string gradient = Linear("red", "blue");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "concurrent " << (mode == ThreadingMode::ConcurrentDom));
    const auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
    const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
    SVGDocument* host = nullptr;
    int calls = 0;
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = family;
    settings.resourceLoader = std::make_unique<RecordingLoader>(server);
    settings.svgParseCallback = [&](const std::vector<uint8_t>& bytes, ParseWarningSink& warnings) {
      ++calls;
      EXPECT_FALSE(host->handle()->currentThreadHasAccess());
      return ParseForCallback(bytes, warnings, family);
    };
    SVGDocument document = Parse(Host(kFileRect), std::move(settings));
    document.setThreadingMode(mode);
    host = &document;
    server->onRequest = [&] { EXPECT_FALSE(document.handle()->currentThreadHasAccess()); };
    for (int frame = 0; frame < 3; ++frame) {
      ExpectDraws(document, gradient + kLocalRect, "file_application_parser");
    }
    EXPECT_EQ(calls, 1);
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

/// Referenced files are loaded before or after the render tree is built, not meanwhile.
TEST(ExternalPaintServerFileTests, TheRenderTreeIsCompleteWhenTheLoaderRuns) {
  const std::string gradient = Linear("red", "blue");
  const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
  SVGDocument document = ParseWithFiles(
      Host(kFileRect + "<rect width=\"9\" height=\"9\" stroke=\"url(missing.svg#g)\"/>"), server);
  server->onRequest = [&document] {
    const auto& registry = document.registry();
    const auto* state = registry.ctx().find<components::RenderTreeState>();
    ASSERT_NE(state, nullptr);
    EXPECT_TRUE(state->hasBeenBuilt);
    EXPECT_FALSE(state->needsFullRebuild);
  };
  for (int frame = 0; frame < 2; ++frame) {
    ExpectDraws(document, gradient + kLocalRect, "file_complete_tree");
  }
  EXPECT_THAT(server->requests, ElementsAre("paint.svg", "missing.svg"));
}

/// Nothing but the drawing of the filter uses an element in `<defs>`.
TEST(ExternalPaintServerFileTests, ReachesAnElementThatOnlyFeImageDraws) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const auto content = [](std::string_view paint) {
    return "<defs><g id=\"s\" fill=\"" + std::string(paint) +
           "\"><rect x=\"2\" y=\"2\" width=\"12\" height=\"20\"/>"
           "<rect width=\"9\" height=\"9\" fill=\"url(hidden.svg#g)\" display=\"none\"/></g>"
           "<rect width=\"9\" height=\"9\" fill=\"url(unused.svg#g)\"/></defs>"
           "<filter id=\"f\" filterUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\">"
           "<feImage href=\"#s\"/></filter><rect width=\"32\" height=\"32\" filter=\"url(#f)\"/>";
  };
  const std::string gradient = Linear("red", "blue");
  ExpectDifferentDrawing(gradient + content("url(#g)"), content("lime"), "file_fe_image");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "concurrent " << (mode == ThreadingMode::ConcurrentDom));
    const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
    SVGDocument document = ParseWithFiles(Host(content("url(paint.svg#g) lime")), server);
    document.setThreadingMode(mode);
    for (int frame = 0; frame < 3; ++frame) {
      ExpectDraws(document, gradient + content("url(#g)"), "file_fe_image");
      EXPECT_EQ(LinearGradientCount(document), 1u);
    }
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

/// What such an element refers to is found only during the drawing. The file is there before.
TEST(ExternalPaintServerFileTests, ReachesAUseThatOnlyFeImageDraws) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const std::string gradient = Linear("red", "blue");
  const auto uses = FeImageUses("url(paint.svg#g) lime");
  const auto expected = FeImageUses("url(#g)");
  const auto fallback = FeImageUses("lime");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    for (std::size_t i = 0; i < uses.size(); ++i) {
      SCOPED_TRACE(testing::Message()
                   << uses[i].first << ", concurrent " << (mode == ThreadingMode::ConcurrentDom));
      ExpectDifferentDrawing(gradient + expected[i].second, fallback[i].second,
                             "file_fe_image_" + uses[i].first);
      const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
      SVGDocument document = ParseWithFiles(Host(uses[i].second), server);
      document.setThreadingMode(mode);
      for (int frame = 0; frame < 3; ++frame) {
        ExpectDraws(document, gradient + expected[i].second, "file_fe_image_" + uses[i].first);
        EXPECT_EQ(LinearGradientCount(document), 1u);
      }
      EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
    }
  }
}

/// A filter loads the file only when a drawn element uses it. It can also be used by what another
/// `<feImage>` draws.
TEST(ExternalPaintServerFileTests, OnlyAUsedFilterRequestsThePaintOfItsFeImage) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not available";
  }
  const std::string size = " width=\"32\" height=\"32\"";
  const std::string space = "Units=\"userSpaceOnUse\"" + size;
  const std::string filtered = "<rect" + size + " filter=\"url(#inner)\"/>";
  const std::pair<std::string_view, std::string> targets[] = {
      {"painted element", "<use id=\"s\" href=\"#r\"/>"},
      {"element with a filter", "<g id=\"s\">" + filtered + "</g>"},
      {"use of it", "<g id=\"k\">" + filtered + "</g><use id=\"s\" href=\"#k\"/>"},
      {"use with a filter",
       "<circle id=\"k\" r=\"9\"/><use id=\"s\" href=\"#k\" filter=\"url(#inner)\"/>"},
      {"mask", "<mask id=\"k\" mask" + space + ">" + filtered + "</mask><rect id=\"s\"" + size +
                   " mask=\"url(#k)\"/>"},
      {"pattern", "<pattern id=\"k\" pattern" + space + ">" + filtered +
                      "</pattern><rect id=\"s\"" + size + " fill=\"url(#k)\"/>"},
      {"marker",
       "<marker id=\"k\" markerUnits=\"userSpaceOnUse\" markerWidth=\"32\" "
       "markerHeight=\"32\">" +
           filtered + "</marker><path id=\"s\" d=\"M0 0H9\" marker-start=\"url(#k)\"/>"},
  };
  const auto content = [&](const std::string& target, std::string_view paint) {
    const auto filter = [&](std::string_view id, std::string_view image) {
      return "<filter id=\"" + std::string(id) + "\" filter" + space + "><feImage href=\"#" +
             std::string(image) + "\"/></filter>";
    };
    return "<defs><rect id=\"r\" x=\"2\" y=\"2\" width=\"12\" height=\"20\" fill=\"" +
           std::string(paint) + "\"/>" + target + "</defs>" + filter("inner", "r") +
           filter("outer", "s") + "<rect id=\"user\"" + size + " fill=\"lime\"/>";
  };
  const std::string gradient = Linear("red", "blue");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    for (const auto& [label, target] : targets) {
      SCOPED_TRACE(testing::Message()
                   << label << ", concurrent " << (mode == ThreadingMode::ConcurrentDom));
      const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
      SVGDocument document = ParseWithFiles(Host(content(target, "url(paint.svg#g)")), server);
      document.setThreadingMode(mode);
      SVGDocument expected = Parse(Host(gradient + content(target, "url(#g)")));
      CompareBitmapToBitmap(Draw(document), Draw(expected), "file_fe_image_unused",
                            PixelmatchIdentityParams());
      EXPECT_THAT(server->requests, IsEmpty());

      Get(document, "#user").setAttribute("filter", "url(#outer)");
      Get(expected, "#user").setAttribute("filter", "url(#outer)");
      for (int frame = 0; frame < 2; ++frame) {
        CompareBitmapToBitmap(Draw(document), Draw(expected), "file_fe_image_used",
                              PixelmatchIdentityParams());
        EXPECT_EQ(LinearGradientCount(document), 1u);
      }
      EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
    }
  }
}

/// What the drawing of the filter does not show needs no file.
TEST(ExternalPaintServerFileTests, AUseThatOnlyFeImageDrawsRequestsNoHiddenPaint) {
  const std::string unseen = "<rect width=\"9\" height=\"9\" fill=\"url(unseen.svg#g)\"/>";
  const std::pair<std::string_view, std::string> cases[] = {
      {"not displayed", "<g id=\"r\"><g display=\"none\">" + unseen + "</g></g>" + unseen +
                            "<g id=\"s\"><use href=\"#r\"/></g>"},
      {"symbol in the target", "<g id=\"s\"><symbol>" + unseen + "</symbol></g>"},
      {"symbol in a symbol", "<symbol id=\"y\"><symbol>" + unseen +
                                 "</symbol></symbol><g id=\"s\"><use href=\"#y\"/></g>"},
      {"symbol as the target", "<symbol id=\"s\">" + unseen + "</symbol>"},
      {"other child of a switch", "<switch id=\"s\"><circle r=\"9\"/>" + unseen + "</switch>"},
      {"other language", "<g id=\"s\"><g systemLanguage=\"xx\">" + unseen + "</g></g>"},
      {"definitions in the target",
       "<g id=\"s\"><defs>" + unseen + "</defs><mask id=\"m\">" + unseen + "</mask></g>"},
      {"clip path",
       "<clipPath id=\"c\">" + unseen +
           "</clipPath><rect id=\"s\" width=\"9\" height=\"9\" clip-path=\"url(#c)\"/>"},
  };
  for (const auto& [label, definitions] : cases) {
    SCOPED_TRACE(label);
    const auto server = ServerWith({});
    SVGDocument document =
        ParseWithFiles(Host("<defs>" + definitions +
                            "</defs><filter id=\"f\"><feImage href=\"#s\"/></filter>"
                            "<rect width=\"32\" height=\"32\" filter=\"url(#f)\"/>"),
                       server);
    Draw(document);
    EXPECT_THAT(server->requests, IsEmpty());
  }
}

/// A renderer keeps the images that `<feImage>` draws. They must not keep the fallback.
TEST(ExternalPaintServerFileTests, AFileThatArrivesLaterReachesAStoredFilterImage) {
  if (!kThreadingEnabled || !ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects or threads are not available";
  }
  const auto content = [](std::string_view paint) {
    return "<rect id=\"t\" x=\"2\" y=\"2\" width=\"12\" height=\"20\" fill=\"" +
           std::string(paint) +
           "\"/><rect width=\"32\" height=\"32\" fill=\"white\"/>"
           "<filter id=\"f\" filterUnits=\"userSpaceOnUse\" width=\"32\" height=\"32\">"
           "<feImage href=\"#t\"/></filter><rect width=\"32\" height=\"32\" filter=\"url(#f)\"/>";
  };
  const std::string gradient = Linear("red", "blue");
  const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
  SVGDocument document = ParseWithFiles(Host(content("url(paint.svg#g) lime")), server);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  Renderer renderer;
  {
    const DocumentWriteAccess access = document.writeAccess();
    renderer.draw(document);
  }
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(content("lime")),
                        "external_paint_file_filter_image_before", PixelmatchIdentityParams());
  renderer.draw(document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(gradient + content("url(#g)")),
                        "external_paint_file_filter_image_after", PixelmatchIdentityParams());
}

TEST(ExternalPaintServerFileTests, TheLoaderCanUseTheDocument) {
  const std::string gradient = Linear("red", "blue");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "concurrent " << (mode == ThreadingMode::ConcurrentDom));
    const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
    SVGDocument document = ParseWithFiles(Host(gradient + kCallbackContent), server);
    document.setThreadingMode(mode);
    ExpectDraws(document, kCallbackContent, "file_loader_before");
    server->onRequest = [&document] { UseDocumentInCallback(document); };
    UsePaint(document, "url(paint.svg#g)");

    SVGDocument expected = Parse(Host(gradient + kCallbackContent));
    UsePaint(expected, "url(#g)");
    Get(expected, "#other").setAttribute("width", "20");
    for (int frame = 0; frame < 2; ++frame) {
      CompareBitmapToBitmap(Draw(document), Draw(expected), "external_paint_file_loader_after",
                            PixelmatchIdentityParams());
    }
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

TEST(ExternalPaintServerFileTests, LoadingAFileRepeatsNoWarning) {
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "concurrent " << (mode == ThreadingMode::ConcurrentDom));
    SVGDocument document =
        ParseWithFiles(Host("<use href=\"#missing\"/>" + kFileRect),
                       ServerWith({{"paint.svg", Svg("", Linear("red", "blue"))}}));
    document.setThreadingMode(mode);
    EXPECT_THAT(WarningsOfDraw(document), ElementsAre(HasSubstr("'#missing'")));
  }
}

/// A URL with invalid bytes is not repeated in the warning.
TEST(ExternalPaintServerFileTests, WarnsAboutAnInvalidUrlWithoutPrintingIt) {
  const auto server = std::make_shared<FileServer>();
  SVGDocument document = ParseWithFiles(Host("<rect width=\"32\" height=\"32\"/>"), server);
  Get(document, "rect").setAttribute("fill", "url(\"paint\xFF.svg#g\") lime");
  EXPECT_THAT(WarningsOfDraw(document),
              ElementsAre("Rejected a paint server reference with an invalid URL"));
  ExpectDraws(document, kFallbackRect, "file_invalid_url");
  EXPECT_THAT(server->requests, IsEmpty());
}

TEST(ExternalPaintServerFileTests, RequestsEachFileThatIsPaintedOnce) {
  const auto server = ServerWith(
      {{"a.svg", Svg("", Linear("red", "blue") + "<rect id=\"shape\" width=\"4\" height=\"4\"/>")},
       {"b.svg", Svg("width=\"8\" height=\"8\"", Linear("lime", "black"))}});
  SVGDocument document = ParseWithFiles(
      Host("<rect id=\"r\" width=\"9\" height=\"9\" fill=\"url(a.svg#g)\" stroke=\"url(b.svg#g)\"/>"
           "<rect y=\"10\" width=\"9\" height=\"9\" fill=\"url(b.svg#g)\" stroke=\"url(a.svg#g)\"/>"
           "<rect y=\"20\" width=\"9\" height=\"9\" fill=\"url(missing.svg#g)\"/>"
           "<rect y=\"20\" width=\"9\" height=\"9\" fill=\"url(missing.svg#h)\"/>"
           "<use x=\"20\" href=\"a.svg#shape\"/>"
           "<image x=\"20\" y=\"20\" width=\"8\" height=\"8\" href=\"b.svg\"/>"
           // None of these is drawn, or needs a file.
           "<rect width=\"9\" height=\"9\" fill=\"url(hidden.svg#g)\" display=\"none\"/>"
           "<g display=\"none\"><rect width=\"9\" height=\"9\" stroke=\"url(hidden2.svg#g)\"/></g>"
           "<defs><rect width=\"9\" height=\"9\" fill=\"url(defs.svg#g)\"/></defs>"
           "<rect width=\"0\" height=\"0\" fill=\"url(whole.svg)\" stroke=\"url(empty.svg#)\"/>"
           "<rect width=\"1\" height=\"1\" fill=\"url(#missing)\"/>"),
      server);
  Draw(document);
  Get(document, "#r").setAttribute("width", "8");
  Draw(document);
  EXPECT_THAT(server->requests, UnorderedElementsAre("a.svg", "b.svg", "missing.svg"));
}

TEST(ExternalPaintServerFileTests, UsesTheStylesAndTheViewportOfItsOwnFile) {
  const auto server = ServerWith(
      {{"paint.svg", Svg("viewBox=\"0 0 16 8\"",
                         "<style>.a { stop-color: red }</style><g color=\"blue\">"
                         "<linearGradient id=\"g\" gradientUnits=\"userSpaceOnUse\" x2=\"100%\">"
                         "<stop class=\"a\"/><stop offset=\"1\" stop-color=\"currentColor\"/>"
                         "</linearGradient></g>")}});
  SVGDocument document =
      ParseWithFiles(Host("<style>stop, .a { stop-color: lime !important }</style>"
                          "<g color=\"lime\">" +
                          kFileRect + "</g>"),
                     server);
  ExpectDraws(document,
              Linear("red", "blue", "gradientUnits=\"userSpaceOnUse\" x2=\"16\"") + kLocalRect,
              "file_own_styles");
}

/// An embedded file may load nothing itself, so no reference in it can lead to a cycle.
TEST(ExternalPaintServerFileTests, AFileLoadsNoOtherFile) {
  const std::string template1 = "<linearGradient id=\"t\" x1=\".5\" x2=\".6\"/>";
  const struct {
    std::string_view label;
    std::string content;        //!< Of `paint.svg`.
    std::string_view expected;  //!< Attributes of the same gradient in the document.
  } cases[] = {
      {"own_template", template1 + Linear("red", "blue", "href=\"#t\""), "x1=\".5\" x2=\".6\""},
      {"own_url", template1 + Linear("red", "blue", "href=\"paint.svg#t\""), "x1=\".5\" x2=\".6\""},
      {"third_file", Linear("red", "blue", "href=\"third.svg#t\""), ""},
      {"host", Linear("red", "blue", "href=\"host.svg#t\""), ""},
      {"other_resources",
       "<style>@import \"third.css\";</style><image href=\"third.svg\" width=\"9\" height=\"9\"/>"
       "<use href=\"third.svg#t\"/><rect width=\"9\" height=\"9\" fill=\"url(host.svg#g)\"/>" +
           Linear("red", "blue"),
       ""},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.label);
    const auto server = ServerWith({{"paint.svg", Svg("", test.content)},
                                    {"third.svg", Svg("", template1)},
                                    {"third.css", "stop { stop-color: lime }"}});
    SVGDocument::Settings settings;
    settings.documentUrl = "https://example.test/host.svg";
    settings.resourceLoader = std::make_unique<RecordingLoader>(server);
    SVGDocument document = Parse(Host(template1 + kFileRect), std::move(settings));
    ExpectDraws(document, Linear("red", "blue", test.expected) + kLocalRect,
                "file_" + std::string(test.label));
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

TEST(ExternalPaintServerFileTests, UnusableFilesGiveTheFallback) {
  const struct {
    std::string_view label;
    std::optional<std::string> file;
  } cases[] = {
      {"missing_file", std::nullopt},
      {"missing_id", Svg("", "<linearGradient id=\"other\"/>")},
      {"other_element", Svg("", "<rect id=\"g\" width=\"9\" height=\"9\"/>")},
      {"pattern", Svg("",
                      "<pattern id=\"g\" width=\"1\" height=\"1\"><rect width=\"9\" height=\"9\"/>"
                      "</pattern>")},
      {"broken_xml", "<svg xmlns=\"http://www.w3.org/2000/svg\"><linearGradient"},
      {"empty", ""},
  };
  for (const auto& test : cases) {
    for (const PaintUse& use : PaintUses()) {
      const std::string label = std::string(test.label) + "_" + std::string(use.label);
      SCOPED_TRACE(label);
      for (const std::string_view fallback : {"lime", "none"}) {
        const auto server = std::make_shared<FileServer>();
        if (test.file) {
          server->files["paint.svg"] = *test.file;
        }
        SVGDocument document =
            ParseWithFiles(Host(use.content("url(paint.svg#g) " + std::string(fallback))), server);
        ExpectDraws(document, use.content(fallback), "file_fallback_" + label);
        EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
      }
    }
  }
}

TEST(ExternalPaintServerFileTests, WarnsOnceAboutAFileThatCannotBeLoaded) {
  const auto server = std::make_shared<FileServer>();
  SVGDocument document = ParseWithFiles(Host(kFileRect + kFileRect), server);
  EXPECT_THAT(WarningsOfDraw(document),
              ElementsAre("Failed to load a paint server from 'paint.svg': File not found"));
  Get(document, "rect").setAttribute("width", "10");
  EXPECT_THAT(WarningsOfDraw(document), IsEmpty());
}

TEST(ExternalPaintServerFileTests, SecureModesRefuseAFileThatIsAlreadyLoaded) {
  const std::string gradient = Linear("red", "blue");
  for (const ProcessingMode mode : {ProcessingMode::SecureAnimated, ProcessingMode::SecureStatic}) {
    SCOPED_TRACE(static_cast<int>(mode));
    const auto setMode = [](SVGDocument& document, ProcessingMode newMode) {
      ChangeResources(document, [newMode](components::ResourceManagerContext& resources) {
        resources.setProcessingMode(newMode);
      });
    };
    const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
    SVGDocument secure = ParseWithFiles(Host(kFileRect + kFileRect), server, mode);
    EXPECT_THAT(WarningsOfDraw(secure), ElementsAre(StartsWith("Paint servers in other files")));
    ExpectDraws(secure, kFallbackRect, "file_secure");
    EXPECT_THAT(server->requests, IsEmpty());

    SVGDocument document = ParseWithFiles(Host(kFileRect), server);
    ExpectDraws(document, gradient + kLocalRect, "file_before_secure");
    setMode(document, mode);
    EXPECT_THAT(WarningsOfDraw(document), ElementsAre(StartsWith("Paint servers in other files")));
    ExpectDraws(document, kFallbackRect, "file_secure_after_loading");
    setMode(document, ProcessingMode::DynamicInteractive);
    ExpectDraws(document, gradient + kLocalRect, "file_after_secure");
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

TEST(ExternalPaintServerFileTests, WarnsOnceWithoutALoader) {
  SVGDocument document = Parse(Host(kFileRect + kFileRect));
  EXPECT_THAT(WarningsOfDraw(document),
              ElementsAre("Paint servers in other files were not loaded: no ResourceLoader "
                          "provided"));
  Get(document, "rect").setAttribute("width", "10");
  EXPECT_THAT(WarningsOfDraw(document), IsEmpty());
  ExpectDraws(document, kFallbackRect, "file_no_loader");
}

/// A URL in a style sheet is relative to that sheet, which can be in another folder.
TEST(ExternalPaintServerFileTests, UrlsInImportedStyleSheetsAreRelativeToTheSheet) {
  const std::string beside = Linear("red", "blue");
  const std::string above = Linear("lime", "black");
  const std::string shapes =
      "<rect class=\"fill\" width=\"32\" height=\"10\"/>"
      "<path class=\"stroke\" d=\"M0 15H32\" stroke-width=\"8\"/>"
      "<rect class=\"variable\" y=\"21\" width=\"32\" height=\"5\"/>"
      "<rect class=\"own\" y=\"27\" width=\"32\" height=\"5\"/>";
  const std::string own =
      "<linearGradient id=\"own\"><stop stop-color=\"purple\"/>"
      "</linearGradient>";
  for (const std::string_view documentUrl : {"", "https://example.test/host.svg"}) {
    SCOPED_TRACE(documentUrl);
    const auto server = ServerWith({{"css/theme.css",
                                     ".fill { fill: url(paint.svg#g) }"
                                     ".stroke { stroke: url('../paint.svg#g') }"
                                     ".variable { --paint: url(paint.svg#g); fill: var(--paint) }"
                                     ".own { fill: url(#own) }"},
                                    {"css/paint.svg", Svg("", beside)},
                                    {"paint.svg", Svg("", above)}});
    SVGDocument::Settings settings;
    settings.documentUrl = RcString(documentUrl);
    settings.resourceLoader = std::make_unique<RecordingLoader>(server);
    SVGDocument document = Parse(Host("<style>@import \"css/theme.css\";</style>" + own + shapes),
                                 std::move(settings));
    std::string aboveHere = above;
    aboveHere.replace(aboveHere.find("\"g\""), 3, "\"above\"");
    ExpectDraws(document,
                "<style>.fill, .variable { fill: url(#g) } .stroke { stroke: url(#above) }"
                ".own { fill: url(#own) }</style>" +
                    own + beside + aboveHere + shapes,
                "file_imported_css");
    EXPECT_THAT(server->requests,
                UnorderedElementsAre("css/theme.css", "css/paint.svg", "paint.svg"));
  }
}

/// A `data:` style sheet has no folder, so a relative URL in it names no file.
TEST(ExternalPaintServerFileTests, RelativeUrlsInDataStyleSheetsRequestNothing) {
  const auto server = ServerWith({{"paint.svg", Svg("", Linear("red", "blue"))}});
  SVGDocument document = ParseWithFiles(
      Host("<style>@import \"data:text/css,rect{fill:url(paint.svg%23g) lime}\";</style>"
           "<rect width=\"32\" height=\"32\"/>"),
      server);
  ExpectDraws(document, kFallbackRect, "file_data_css");
  EXPECT_THAT(server->requests, IsEmpty());
}

TEST(ExternalPaintServerFileTests, MaskShowsNothingIfALimitRefusedTheFile) {
  const std::string black = Linear("black", "black");
  const std::string masked =
      MaskedSquare("<rect width=\"9\" height=\"32\" fill=\"url(@) white\"/>");
  const auto maskedWith = [&](std::string_view url) {
    std::string result = masked;
    return result.replace(result.find('@'), 1, url);
  };
  const std::string longUrl = std::string(5000, 'a') + ".svg";
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    const auto expectDraws = [&](const std::string& content, const std::string& expected,
                                 const std::shared_ptr<FileServer>& server,
                                 std::string_view label) {
      SCOPED_TRACE(testing::Message()
                   << label << ", concurrent " << (mode == ThreadingMode::ConcurrentDom));
      SVGDocument document = ParseWithFiles(Host(content), server);
      document.setThreadingMode(mode);
      ExpectDraws(document, expected, "file_mask_" + std::string(label));
    };
    const auto newServer = [&] {
      const auto server = ServerWith({{"paint.svg", Svg("", black)}});
      server->tooLarge = {"large.svg"};
      return server;
    };
    expectDraws(maskedWith("paint.svg#g"), black + maskedWith("#g"), newServer(), "loaded");
    expectDraws(maskedWith("missing.svg#g"), MaskedSquare(""), newServer(), "missing");
    expectDraws(maskedWith("large.svg#g"), "", newServer(), "large");
    expectDraws(DocumentsPastTheLimit() + maskedWith("paint.svg#g"), "", newServer(), "documents");

    // A URL over the limit is not requested, and later files still load.
    const auto server = newServer();
    const auto corner = [](std::string_view paint) {
      return "<rect width=\"4\" height=\"4\" fill=\"" + std::string(paint) + "\"/>";
    };
    expectDraws(maskedWith(longUrl + "#g") + corner("url(paint.svg#g)"), corner("black"), server,
                "long_url");
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

/// The loader answers a limited number of requests for a document.
TEST(ExternalPaintServerFileTests, MaskShowsNothingAfterTooManyRequests) {
  constexpr size_t kLimit =
      components::ResourceManagerContext::kDefaultMaximumExternalFetchAttempts;
  std::string content;
  for (size_t i = 0; i < kLimit; ++i) {
    content += "<rect x=\"-9\" width=\"3\" height=\"3\" fill=\"url(missing" + std::to_string(i) +
               ".svg#g)\"/>";
  }
  content += MaskedSquare("<rect width=\"9\" height=\"32\" fill=\"url(paint.svg#g) white\"/>");
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "concurrent " << (mode == ThreadingMode::ConcurrentDom));
    const auto server = ServerWith({{"paint.svg", Svg("", Linear("black", "black"))}});
    SVGDocument document = ParseWithFiles(Host(content), server);
    document.setThreadingMode(mode);
    ExpectDraws(document, "", "file_mask_requests");
    ExpectDraws(document, "", "file_mask_requests_again");
    EXPECT_THAT(server->requests, SizeIs(kLimit));
  }
}

/// The loader draws the document while it answers the last request that is allowed.
TEST(ExternalPaintServerFileTests, ADrawingInTheLastRequestDoesNotRefuseTheFile) {
  constexpr size_t kLimit =
      components::ResourceManagerContext::kDefaultMaximumExternalFetchAttempts;
  std::string content;
  for (size_t i = 0; i + 1 < kLimit; ++i) {
    content += "<rect x=\"-9\" width=\"3\" height=\"3\" fill=\"url(missing" + std::to_string(i) +
               ".svg#g)\"/>";
  }
  const std::string gradient = Linear("red", "blue");
  const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
  SVGDocument document = ParseWithFiles(Host(content + kFileRect), server);
  server->onRequest = [&] {
    if (server->requests.back() == "paint.svg") {
      Draw(document);
    }
  };
  ExpectDraws(document, gradient + kLocalRect, "file_last_request");
  EXPECT_THAT(server->requests, SizeIs(kLimit));
}

/// The application has the file only after the first frames, and gives the document a new loader.
TEST(ExternalPaintServerFileTests, AFileThatArrivesLaterReachesTheNextFrame) {
  const std::string gradient = Linear("red", "blue");
  for (const PaintUse& use : PaintUses()) {
    SCOPED_TRACE(use.label);
    const std::string content = use.content("url(paint.svg#g) lime");
    SVGDocument document = ParseWithFiles(Host(content), std::make_shared<FileServer>());
    for (int frame = 0; frame < 3; ++frame) {
      ExpectDraws(document, use.content("lime"), "file_late_before");
    }
    const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
    SetFiles(document, server);
    for (int frame = 0; frame < 3; ++frame) {
      ExpectDraws(document, gradient + use.content("url(#g)"),
                  "file_late_after_" + std::string(use.label));
    }
    EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
  }
}

/// The image of one element is cut out around what the element paints.
TEST(ExternalPaintServerFileTests, AFileThatArrivesLaterChangesTheBoundsOfText) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    GTEST_SKIP() << "Text is not available";
  }
  const std::string gradient = Linear("red", "blue");
  const auto text = [](std::string_view paint) {
    return "<text id=\"t\" x=\"1\" y=\"26\" font-size=\"14\">A<tspan dy=\"-10\" fill=\"" +
           std::string(paint) + "\">B</tspan></text>";
  };
  const auto image = [](SVGDocument& document) {
    Renderer renderer;
    return renderer.renderElement(Get(document, "#t"), Vector2i(32, 32)).bitmap();
  };
  SVGDocument document =
      ParseWithFiles(Host(text("url(paint.svg#g)")), std::make_shared<FileServer>());
  SVGDocument without = Parse(Host(text("none")));
  CompareBitmapToBitmap(image(document), image(without), "external_paint_file_bounds_before",
                        PixelmatchIdentityParams());

  SetFiles(document, ServerWith({{"paint.svg", Svg("", gradient)}}));
  SVGDocument with = Parse(Host(gradient + text("url(#g)")));
  CompareBitmapToBitmap(image(document), image(with), "external_paint_file_bounds_after",
                        PixelmatchIdentityParams());
}

TEST(ExternalPaintServerFileTests, AFileThatArrivesLaterReachesARetainedLayer) {
  const std::string gradient = Linear("red", "blue");
  const auto content = [](std::string_view paint) {
    return "<rect id=\"r\" x=\"4\" y=\"4\" width=\"24\" height=\"24\" filter=\"blur(0.5px)\" "
           "fill=\"" +
           std::string(paint) + "\"/>";
  };
  SVGDocument document =
      ParseWithFiles(Host(content("url(paint.svg#g) lime")), std::make_shared<FileServer>());
  Renderer renderer;
  compositor::CompositorController compositor(document, renderer);
  const auto renderFrame = [&]() {
    compositor.renderFrame(RenderViewport{.size = Vector2d(document.canvasSize())});
  };
  renderFrame();
  compositor.promoteEntity(Get(document, "#r").entityHandle().entity());
  renderFrame();
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(content("lime")),
                        "external_paint_file_layer", PixelmatchIdentityParams());

  SetFiles(document, ServerWith({{"paint.svg", Svg("", gradient)}}));
  renderFrame();
  CompareBitmapToBitmap(renderer.takeSnapshot(), DrawHost(gradient + content("url(#g)")),
                        "external_paint_file_layer_changed", PixelmatchIdentityParams());
}

/// The loader never runs while the document is locked, so a thread that keeps it locked gets the
/// fallback. The next frame without the lock loads the file.
TEST(ExternalPaintServerFileTests, ALockedDocumentUsesTheFallbackUntilItCanLoad) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  const std::string gradient = Linear("red", "blue");
  const auto server = ServerWith({{"paint.svg", Svg("", gradient)}});
  SVGDocument document = ParseWithFiles(Host(kFileRect), server);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  {
    const DocumentWriteAccess access = document.writeAccess();
    for (int frame = 0; frame < 2; ++frame) {
      ExpectDraws(document, kFallbackRect, "file_locked");
    }
    EXPECT_THAT(server->requests, IsEmpty());
  }
  for (int frame = 0; frame < 2; ++frame) {
    ExpectDraws(document, gradient + kLocalRect, "file_unlocked");
  }
  EXPECT_THAT(server->requests, ElementsAre("paint.svg"));
}

}  // namespace
}  // namespace donner::svg
