#include "donner/editor/PreviewCursor.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererImageIO.h"

namespace donner::editor {
namespace {

using testing::AllOf;
using testing::ElementsAre;
using testing::ElementsAreArray;
using testing::Eq;
using testing::Field;
using testing::IsEmpty;
using testing::Optional;
using testing::Pair;
using testing::StartsWith;
using testing::UnorderedElementsAre;

/// Number of requests for each URL.
using LoadCounts = std::map<std::string, int>;

/// Returns a 4x2 image for each URL, and counts the requests.
class CountingLoader final : public svg::ResourceLoaderInterface {
public:
  explicit CountingLoader(LoadCounts* counts) : counts_(counts) {}

  std::variant<std::vector<uint8_t>, svg::ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    ++(*counts_)[std::string(url)];
    const std::vector<uint8_t> pixels(4 * 2 * 4, 255);
    return svg::RendererImageIO::writeRgbaPixelsToPngMemory(pixels, 4, 2);
  }

private:
  LoadCounts* counts_;
};

/// What a window showed: the platform cursor, and whether it came with an image.
struct ShownCursor {
  svg::PlatformCursor cursor = svg::PlatformCursor::Arrow;
  bool hasImage = false;

  bool operator==(const ShownCursor&) const = default;
};

void PrintTo(const ShownCursor& shown, std::ostream* os) {
  *os << shown.cursor << (shown.hasImage ? " with an image" : "");
}

/// Stands in for a window.
class FakeHost final : public DocumentCursorHost {
public:
  bool showDocumentCursor(const svg::ResolvedCursor& cursor) override {
    if (!available) {
      return false;
    }
    shown.push_back({cursor.platformCursor, cursor.image.has_value()});
    showsDocument = true;
    return true;
  }

  bool showsDocumentCursor() const override { return showsDocument; }

  std::vector<ShownCursor> shown;
  bool showsDocument = false;
  bool available = true;
};

class PreviewCursorTest : public testing::Test {
protected:
  svg::SVGDocument parse(std::string_view content) {
    svg::SVGDocument::Settings settings;
    settings.resourceLoader = std::make_unique<CountingLoader>(&loads_);
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    auto parsed = svg::parser::SVGParser::ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">)svg" +
            std::string(content) + "</svg>",
        warnings, svg::parser::SVGParser::Options(), std::move(settings));
    EXPECT_THAT(parsed, NoParseError());
    return std::move(parsed).result();
  }

  bool update(const svg::SVGDocument& document, const Vector2d& point, std::uint64_t version = 1,
              double deviceScaleFactor = 1.0) {
    return cursor_.update(
        document,
        {.documentPoint = point, .frameVersion = version, .deviceScaleFactor = deviceScaleFactor},
        host_);
  }

  LoadCounts loads_;
  FakeHost host_;
  PreviewCursor cursor_;
};

TEST_F(PreviewCursorTest, ShowsTheKeywordOfTheElementUnderThePointer) {
  const svg::SVGDocument document = parse(R"svg(
    <a href="https://example.com/"><rect width="20" height="20"/></a>
    <rect x="20" width="20" height="20" cursor="crosshair"/>
    <rect x="40" width="20" height="20" cursor="none"/>)svg");

  EXPECT_TRUE(update(document, Vector2d(10, 10)));
  EXPECT_TRUE(update(document, Vector2d(30, 10)));
  EXPECT_TRUE(update(document, Vector2d(50, 10)));
  EXPECT_TRUE(update(document, Vector2d(90, 90)));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::PointingHand},
                                       ShownCursor{svg::PlatformCursor::Crosshair},
                                       ShownCursor{svg::PlatformCursor::Hidden},
                                       ShownCursor{svg::PlatformCursor::Arrow}));
}

TEST_F(PreviewCursorTest, MovesOverOneElementLoadTheImageOnce) {
  const svg::SVGDocument document = parse(R"svg(
    <rect width="40" height="40" style="cursor: url(hand.png) 1 1, pointer"/>
    <rect x="50" width="40" height="40" style="cursor: url(pen.png), crosshair"/>)svg");

  EXPECT_TRUE(update(document, Vector2d(10, 10)));
  EXPECT_TRUE(update(document, Vector2d(20, 10)));
  EXPECT_TRUE(update(document, Vector2d(20, 10), /*version=*/2));
  EXPECT_TRUE(update(document, Vector2d(30, 30), /*version=*/3));
  EXPECT_THAT(loads_, UnorderedElementsAre(Pair("hand.png", 1)));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::PointingHand, true}));

  EXPECT_TRUE(update(document, Vector2d(60, 10), /*version=*/3));
  EXPECT_THAT(loads_, UnorderedElementsAre(Pair("hand.png", 1), Pair("pen.png", 1)));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::PointingHand, true},
                                       ShownCursor{svg::PlatformCursor::Crosshair, true}));
}

TEST_F(PreviewCursorTest, AnotherCursorInTheWindowIsReplacedWithoutALoad) {
  const svg::SVGDocument document =
      parse(R"svg(<rect width="40" height="40" style="cursor: url(hand.png), pointer"/>)svg");
  EXPECT_TRUE(update(document, Vector2d(10, 10)));

  // The pointer left the canvas, and the editor showed its own cursor.
  host_.showsDocument = false;
  host_.shown.clear();
  EXPECT_TRUE(update(document, Vector2d(10, 10)));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::PointingHand, true}));
  EXPECT_THAT(loads_, UnorderedElementsAre(Pair("hand.png", 1)));
}

TEST_F(PreviewCursorTest, AWindowWithoutCursorsGetsTheCursorLater) {
  const svg::SVGDocument document =
      parse(R"svg(<rect width="40" height="40" style="cursor: url(hand.png), pointer"/>)svg");
  host_.available = false;
  EXPECT_FALSE(update(document, Vector2d(10, 10)));
  EXPECT_FALSE(update(document, Vector2d(10, 10)));
  EXPECT_THAT(host_.shown, IsEmpty());

  host_.available = true;
  EXPECT_TRUE(update(document, Vector2d(10, 10)));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::PointingHand, true}));
  EXPECT_THAT(loads_, UnorderedElementsAre(Pair("hand.png", 1)));
}

TEST_F(PreviewCursorTest, ANewVersionChangesTheCursorUnderAPointerThatRests) {
  svg::SVGDocument document = parse(R"svg(<rect id="r" width="40" height="40"/>)svg");
  EXPECT_TRUE(update(document, Vector2d(10, 10), /*version=*/1));
  document.querySelector("#r")->setAttribute("cursor", "wait");
  EXPECT_TRUE(update(document, Vector2d(10, 10), /*version=*/2));
  document.querySelector("#r")->setAttribute("x", "50");
  EXPECT_TRUE(update(document, Vector2d(10, 10), /*version=*/3));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::Arrow},
                                       ShownCursor{svg::PlatformCursor::Wait},
                                       ShownCursor{svg::PlatformCursor::Arrow}));
}

TEST_F(PreviewCursorTest, TheFirstUpdateReplacesTheCursorOfAnotherDocument) {
  const svg::SVGDocument document = parse("");
  host_.showsDocument = true;
  EXPECT_TRUE(update(document, Vector2d(10, 10)));
  EXPECT_THAT(host_.shown, ElementsAre(ShownCursor{svg::PlatformCursor::Arrow}));
}

TEST_F(PreviewCursorTest, TheScaleOfTheDisplayChoosesTheImage) {
  const svg::SVGDocument document = parse(R"svg(
    <rect width="40" height="40"
          style="cursor: image-set('small.png' 1x, 'large.png' 2x), pointer"/>)svg");
  EXPECT_TRUE(update(document, Vector2d(10, 10), /*version=*/1, /*deviceScaleFactor=*/1.0));
  EXPECT_THAT(loads_, UnorderedElementsAre(Pair("small.png", 1)));
  EXPECT_TRUE(update(document, Vector2d(10, 10), /*version=*/1, /*deviceScaleFactor=*/2.0));
  EXPECT_THAT(loads_, UnorderedElementsAre(Pair("small.png", 1), Pair("large.png", 1)));
}

/// Build a cursor image with the given pixels.
svg::ResolvedCursorImage MakeImage(int width, int height, std::vector<uint8_t> pixels, double scale,
                                   const Vector2d& hotspot = Vector2d::Zero()) {
  svg::ResolvedCursorImage image;
  image.pixels.width = width;
  image.pixels.height = height;
  image.pixels.data = std::move(pixels);
  image.scale = scale;
  image.hotspot = hotspot;
  return image;
}

TEST(DocumentCursorImageTest, AnImageOfOnePixelForEachCssPixelStaysTheSame) {
  const std::vector<uint8_t> pixels = {10, 20, 30, 255, 40, 50, 60, 7};
  const std::optional<DocumentCursorImage> image =
      ScaleDocumentCursorImage(MakeImage(2, 1, pixels, /*scale=*/1.0, Vector2d(1, 0)));
  ASSERT_TRUE(image.has_value());
  EXPECT_THAT(*image, AllOf(Field("width", &DocumentCursorImage::width, 2),
                            Field("height", &DocumentCursorImage::height, 1),
                            Field("hotspotX", &DocumentCursorImage::hotspotX, 1),
                            Field("hotspotY", &DocumentCursorImage::hotspotY, 0),
                            Field("rgba", &DocumentCursorImage::rgba, ElementsAreArray(pixels))));
}

TEST(DocumentCursorImageTest, AHighResolutionImageShrinksWithoutTheColorOfClearPixels) {
  const std::vector<uint8_t> pixels = {
      200, 0, 0, 255, 0, 255, 0, 0, 0, 0, 90, 255, 0, 0, 90, 255,  //
      200, 0, 0, 255, 0, 255, 0, 0, 0, 0, 90, 255, 0, 0, 90, 255,
  };
  const std::optional<DocumentCursorImage> image =
      ScaleDocumentCursorImage(MakeImage(4, 2, pixels, /*scale=*/2.0, Vector2d(3, 1)));
  ASSERT_TRUE(image.has_value());
  EXPECT_THAT(*image, AllOf(Field("width", &DocumentCursorImage::width, 2),
                            Field("height", &DocumentCursorImage::height, 1),
                            Field("hotspotX", &DocumentCursorImage::hotspotX, 1),
                            Field("hotspotY", &DocumentCursorImage::hotspotY, 0),
                            Field("rgba", &DocumentCursorImage::rgba,
                                  ElementsAre(200, 0, 0, 128, 0, 0, 90, 255))));
}

TEST(DocumentCursorImageTest, AnImageThatIsTooLargeIsRefused) {
  const std::vector<uint8_t> pixels(4, 255);
  EXPECT_TRUE(ScaleDocumentCursorImage(MakeImage(1, 1, pixels, 1.0 / 128)).has_value());
  EXPECT_FALSE(ScaleDocumentCursorImage(MakeImage(1, 1, pixels, 1.0 / 130)).has_value());
  EXPECT_FALSE(ScaleDocumentCursorImage(MakeImage(1, 1, pixels, 1e-300)).has_value());
  EXPECT_FALSE(ScaleDocumentCursorImage(MakeImage(1, 1, pixels, 0.0)).has_value());
}

TEST(DocumentCursorCssTest, AKeywordIsWrittenAsInTheDocument) {
  svg::ResolvedCursor cursor;
  EXPECT_THAT(DocumentCursorCss(cursor), Eq("auto"));
  cursor.fallback = svg::CursorType::ZoomIn;
  EXPECT_THAT(DocumentCursorCss(cursor), Eq("zoom-in"));
  cursor.image = MakeImage(1, 1, {1, 2, 3, 255}, /*scale=*/0.0);
  EXPECT_THAT(DocumentCursorCss(cursor), Eq("zoom-in"));
}

TEST(DocumentCursorCssTest, AnImageIsReadBackWithItsScaleAndHotSpot) {
  const std::vector<uint8_t> pixels = {10, 20, 30, 255, 40, 50, 60, 255};
  const auto readBack = [&](double scale, std::string_view prefix) {
    svg::ResolvedCursor cursor;
    cursor.fallback = svg::CursorType::Grab;
    cursor.image = MakeImage(2, 1, pixels, scale, Vector2d(1, 0));
    const std::string css = DocumentCursorCss(cursor);
    EXPECT_THAT(css, StartsWith(prefix));

    ParseWarningSink warnings = ParseWarningSink::Disabled();
    auto parsed = svg::parser::SVGParser::ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 9 9"><style>rect { cursor: )svg" +
            css + R"svg( }</style><rect width="9" height="9"/></svg>)svg",
        warnings);
    EXPECT_THAT(parsed, NoParseError());
    return svg::DonnerController(std::move(parsed).result()).resolveCursorAt(Vector2d(5, 5));
  };
  const auto isImage = [&](double scale) {
    return Optional(AllOf(
        Field("fallback", &svg::ResolvedCursor::fallback, svg::CursorType::Grab),
        Field("image", &svg::ResolvedCursor::image,
              Optional(AllOf(
                  Field("scale", &svg::ResolvedCursorImage::scale, scale),
                  Field("hotspot", &svg::ResolvedCursorImage::hotspot, Vector2d(1, 0)),
                  Field("pixels", &svg::ResolvedCursorImage::pixels,
                        Field("data", &svg::ImageResource::data, ElementsAreArray(pixels))))))));
  };

  EXPECT_THAT(readBack(1.0, "url(\"data:image/png;base64,"), isImage(1.0));
  EXPECT_THAT(readBack(2.0, "image-set(url(\"data:image/png;base64,"), isImage(2.0));
}

}  // namespace
}  // namespace donner::editor
