/// @file
/// WebP images render exactly like PNG images with the same pixels, wherever an image is used. Also
/// runs with the decoder compiled out (`webp_image_no_webp_tests`), where a WebP image renders
/// nothing and warns.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVG.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/ImageLoader.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::svg {
namespace {

// Independently authored 4x4 RGBA image (2x2 quadrants: opaque red, green, blue, and translucent
// amber) stored losslessly as PNG (92 bytes) and WebP (56 bytes) with identical RGBA pixels.
constexpr std::string_view kQuadPngBase64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAQAAAAECAYAAACp8Z5+AAAAI0lEQVR42mP4z8DwH4QZThhBMIaAiMb//yD8/wRDAwhj"
    "CAAAU6Qh4SsU+ccAAAAASUVORK5CYII=";
constexpr std::string_view kQuadWebpBase64 =
    "UklGRjAAAABXRUJQVlA4TCQAAAAvA8AAEBAIEHL8V/gyIRBIhthfNYFAEtP+bh/wPyCsVvf7Qxg=";

/// Serves the independently authored 4x4 RGBA `image.png` and `image.webp` pair.
class ImageResourceLoader final : public ResourceLoaderInterface {
public:
  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    if (url != "image.png" && url != "image.webp") {
      return ResourceLoaderError::NotFound;
    }
    ParseResult<std::vector<uint8_t>> decoded =
        DecodeBase64Data(url == "image.png" ? kQuadPngBase64 : kQuadWebpBase64);
    EXPECT_THAT(decoded, NoParseError());
    return decoded.hasResult() ? std::move(decoded.result()) : std::vector<uint8_t>{};
  }
};

/// Where a document uses its image; `IMAGE` stands for the image URL.
struct ImageUse {
  const char* name;
  std::string_view content;  ///< A string literal.
  bool usesFilter = false;
};

void PrintTo(const ImageUse& use, std::ostream* os) {
  *os << use.name;
}

/// The same pixels as PNG and as WebP: an external file, a data URL, and a single translucent pixel
/// (255, 0, 0, 128) that shows whether alpha is read as straight or premultiplied.
struct ImagePair {
  std::string label;
  std::string png;
  std::string webp;
};

std::vector<ImagePair> ImagePairs() {
  return {
      {"external", "image.png", "image.webp"},
      {"data-url", "data:image/png;base64," + std::string(kQuadPngBase64),
       "data:image/webp;base64," + std::string(kQuadWebpBase64)},
      {"translucent",
       "data:image/png;base64,"
       "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP4z8DQAAAEgQGA8wvcoAAAAABJRU5ErkJ"
       "g"
       "gg==",
       "data:image/webp;base64,UklGRhwAAABXRUJQVlA4TA8AAAAvAAAAEAcQ/Y8CBiKi/wEA"},
  };
}

class WebpImageTests : public testing::TestWithParam<ImageUse> {
protected:
  void SetUp() override {
    if (GetParam().usesFilter &&
        !ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
      GTEST_SKIP() << "This build has no filter effects";
    }
  }

  static SVGDocument Parse(std::string_view url) {
    std::string content(GetParam().content);
    content.replace(content.find("IMAGE"), 5, url);
    SVGDocument::Settings settings;
    settings.resourceLoader = std::make_unique<ImageResourceLoader>();
    ParseWarningSink warnings;
    auto parsed = parser::SVGParser::ParseSVG(
        "<svg xmlns='http://www.w3.org/2000/svg' width='80' height='80'>" + content + "</svg>",
        warnings, {}, std::move(settings));
    EXPECT_THAT(parsed, NoParseError());
    return std::move(parsed.result());
  }

  static RendererBitmap Render(std::string_view url) {
    SVGDocument document = Parse(url);
    return RenderDocumentWithActiveBackend(document);
  }
};

TEST_P(WebpImageTests, RendersLikePngWithTheSamePixels) {
  if (!ImageLoader::IsWebpBuiltIn()) {
    GTEST_SKIP() << "This build has no WebP decoder";
  }
  for (const ImagePair& pair : ImagePairs()) {
    const RendererBitmap expected = Render(pair.png);
    EXPECT_THAT(expected.pixels, testing::Contains(testing::Ne(0))) << pair.label;
    editor::tests::CompareBitmapToBitmap(Render(pair.webp), expected,
                                         std::string("webp-") + GetParam().name + "-" + pair.label,
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST_P(WebpImageTests, BuildWithoutADecoderRendersNothing) {
  if (ImageLoader::IsWebpBuiltIn()) {
    GTEST_SKIP() << "This build decodes WebP";
  }
  for (const ImagePair& pair : ImagePairs()) {
    editor::tests::CompareBitmapToBitmap(
        Render(pair.webp), Render("missing.png"),
        std::string("no-webp-") + GetParam().name + "-" + pair.label,
        editor::tests::PixelmatchIdentityParams());
  }
}

INSTANTIATE_TEST_SUITE_P(
    ImageUses, WebpImageTests,
    testing::Values(
        ImageUse{"Image", "<image x='8' y='8' width='64' height='64' href='IMAGE'/>"},
        ImageUse{"FeImage",
                 "<filter id='f' x='0' y='0' width='1' height='1'><feImage href='IMAGE'/></filter>"
                 "<rect x='8' y='8' width='64' height='64' filter='url(#f)'/>",
                 /*usesFilter=*/true},
        ImageUse{"Pattern",
                 "<pattern id='p' width='32' height='32' patternUnits='userSpaceOnUse'>"
                 "<image width='32' height='32' href='IMAGE'/></pattern>"
                 "<rect x='8' y='8' width='64' height='64' fill='url(#p)'/>"}),
    [](const auto& info) { return std::string(info.param.name); });

TEST(WebpImageLoading, WarnsOnlyWhenTheBuildHasNoDecoder) {
  SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<ImageResourceLoader>();
  ParseWarningSink parseWarnings;
  auto parsed = parser::SVGParser::ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><image href='image.webp'/></svg>", parseWarnings, {},
      std::move(settings));
  ASSERT_THAT(parsed, NoParseError());

  ParseWarningSink warnings;
  parsed.result().registry().ctx().get<components::ResourceManagerContext>().loadResources(
      warnings, [](const css::FontFaceSource&) { return FontSourceVerdict::Font; });
  if (ImageLoader::IsWebpBuiltIn()) {
    EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  } else {
    EXPECT_THAT(warnings.warnings(),
                testing::ElementsAre(testing::Field(
                    "reason", &ParseDiagnostic::reason,
                    testing::Eq("Unsupported format: this build has no WebP decoder"))));
  }
}

}  // namespace
}  // namespace donner::svg
