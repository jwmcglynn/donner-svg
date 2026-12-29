/// @file
/// Animated WebP images play on document time like animated GIF images: a frame change redraws the
/// image without restyling or rebuilding the render tree, and a document in a secure static mode
/// shows the first frame.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVG.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/style/StyleCascadeMetrics.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/ImageLoader.h"
#include "donner/svg/resources/tests/WebpTestFile.h"

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::PixelmatchIdentityParams;
using testing::Eq;
using testing::Field;
using testing::IsFalse;
using testing::IsTrue;
using testing::Pointee;

SVGDocument Parse(std::string_view content, SVGDocument::Settings settings = {}) {
  ParseWarningSink warnings;
  auto parsed =
      parser::SVGParser::ParseSVG("<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8'>" +
                                      std::string(content) + "</svg>",
                                  warnings, {}, std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  return std::move(parsed.result());
}

RendererBitmap Draw(SVGDocument& document) {
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

RendererBitmap DrawRects(std::string_view rects) {
  SVGDocument document = Parse(rects);
  return Draw(document);
}

SVGDocument::Settings SecureStaticSettings() {
  SVGDocument::Settings settings;
  settings.processingMode = ProcessingMode::SecureStatic;
  return settings;
}

class WebpPlaybackTest : public testing::Test {
protected:
  void SetUp() override {
    if (!ImageLoader::IsWebpBuiltIn()) {
      GTEST_SKIP() << "This build does not decode WebP";
    }
  }

  /// An 8x8 image, red for 100 ms, then with a blue square in the middle for 100 ms, twice.
  static std::string AnimatedImage() {
    const std::vector<uint8_t> webp = tests::MakeAnimatedWebp(
        8, 8, 2,
        {{.width = 8, .height = 8, .rgba = {255, 0, 0, 255}},
         {.left = 2, .top = 2, .width = 4, .height = 4, .rgba = {0, 0, 255, 255}, .blend = true}});
    return "<image id='image' width='8' height='8' href='data:image/webp;base64," +
           EncodeBase64Data(webp) + "'/>";
  }

  static constexpr std::string_view kFirstFrame = "<rect width='8' height='8' fill='red'/>";
  static constexpr std::string_view kSecondFrame =
      "<rect width='8' height='8' fill='red'/>"
      "<rect x='2' y='2' width='4' height='4' fill='blue'/>";
};

TEST_F(WebpPlaybackTest, ShowsTheFrameForTheDocumentTime) {
  const RendererBitmap first = DrawRects(kFirstFrame);
  const RendererBitmap second = DrawRects(kSecondFrame);
  SVGDocument document = Parse(AnimatedImage());
  Renderer renderer;
  const auto drawAt = [&](double seconds) {
    document.setTime(seconds);
    renderer.draw(document);
    return renderer.takeSnapshot();
  };
  CompareBitmapToBitmap(drawAt(0.05), first, "webp_play_1_frame_0", PixelmatchIdentityParams());
  CompareBitmapToBitmap(drawAt(0.15), second, "webp_play_1_frame_1", PixelmatchIdentityParams());
  CompareBitmapToBitmap(drawAt(0.25), first, "webp_play_2_frame_0", PixelmatchIdentityParams());
  CompareBitmapToBitmap(drawAt(5.0), second, "webp_after_the_end", PixelmatchIdentityParams());
  CompareBitmapToBitmap(drawAt(0.05), first, "webp_back_to_the_start", PixelmatchIdentityParams());
}

TEST_F(WebpPlaybackTest, UseAndFeImageShowTheFrameForTheDocumentTime) {
  const RendererBitmap first = DrawRects(kFirstFrame);
  const RendererBitmap second = DrawRects(kSecondFrame);
  const auto expectFrames = [&](std::string_view content, const std::string& label) {
    SVGDocument document = Parse("<defs>" + AnimatedImage() + "</defs>" + std::string(content));
    Renderer renderer;
    const auto drawAt = [&](double seconds) {
      document.setTime(seconds);
      renderer.draw(document);
      return renderer.takeSnapshot();
    };
    CompareBitmapToBitmap(drawAt(0.05), first, label + "_frame_0", PixelmatchIdentityParams());
    CompareBitmapToBitmap(drawAt(0.15), second, label + "_frame_1", PixelmatchIdentityParams());
  };
  expectFrames("<use href='#image'/>", "webp_use");
  if (ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    expectFrames(
        "<filter id='f' x='0' y='0' width='8' height='8' filterUnits='userSpaceOnUse'>"
        "<feImage href='#image' x='0' y='0' width='8' height='8'/></filter>"
        "<rect width='8' height='8' filter='url(#f)'/>",
        "webp_fe_image");
  }
}

TEST_F(WebpPlaybackTest, FrameChangeInvalidatesOnlyTheImageContent) {
  SVGDocument document = Parse(AnimatedImage());
  Renderer renderer;
  renderer.draw(document);
  const auto cascaded = [&] {
    return document.registry()
        .ctx()
        .get<components::StyleCascadeMetrics>()
        .counters.elementsCascaded;
  };
  const auto rebuilds = [&] {
    return document.registry().ctx().get<components::RenderTreeState>().counters.fullRebuilds;
  };
  const auto cascadedBefore = cascaded();
  const auto rebuildsBefore = rebuilds();

  document.setTime(0.05);
  EXPECT_THAT(document.hasPendingRenderInvalidation(), IsFalse());
  document.setTime(0.15);
  EXPECT_THAT(document.hasPendingRenderInvalidation(), IsTrue());
  const Entity image = document.querySelector("#image")->entityHandle().entity();
  EXPECT_THAT(document.registry().try_get<components::DirtyFlagsComponent>(image),
              Pointee(Field("flags", &components::DirtyFlagsComponent::flags,
                            Eq(components::DirtyFlagsComponent::ContentFrame))));

  renderer.draw(document);
  EXPECT_THAT(document.hasPendingRenderInvalidation(), IsFalse());
  EXPECT_THAT(cascaded(), Eq(cascadedBefore));
  EXPECT_THAT(rebuilds(), Eq(rebuildsBefore));
}

TEST_F(WebpPlaybackTest, SecureStaticDocumentsKeepTheFirstFrame) {
  const RendererBitmap first = DrawRects(kFirstFrame);
  SVGDocument document = Parse(AnimatedImage(), SecureStaticSettings());
  document.setTime(0.15);
  CompareBitmapToBitmap(Draw(document), first, "webp_secure_static", PixelmatchIdentityParams());

  const std::string inner =
      "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8'>" + AnimatedImage() + "</svg>";
  SVGDocument outer =
      Parse("<image width='8' height='8' href='data:image/svg+xml;base64," +
            EncodeBase64Data(std::vector<uint8_t>(inner.begin(), inner.end())) + "'/>");
  outer.setTime(0.15);
  CompareBitmapToBitmap(Draw(outer), first, "webp_in_an_svg_image", PixelmatchIdentityParams());
}

/// `valid-animated-two-frames.webp` of the image fuzzer: 2x2, rgba(255, 0, 0, 255) and then
/// rgba(0, 255, 0, 255) for 100 ms each.
TEST_F(WebpPlaybackTest, SmallFileWithTwoFramesIsDrawnInEveryMode) {
  constexpr std::string_view kImage =
      "<image width='8' height='8' href='data:image/webp;base64,"
      "UklGRoQAAABXRUJQVlA4WAoAAAACAAAAAQAAAQAAQU5JTQYAAAAAAAAAAABBTk1GKAAAAAAAAAAAAAEA"
      "AAEAAGQAAAJWUDhMDwAAAC8BQAAABxD9j/4HIqL/AQBBTk1GKAAAAAAAAAAAAAEAAAEAAGQAAABWUDhM"
      "DwAAAC8BQAAABxDR//4HIqL/AQA="
      "'/>";
  const RendererBitmap first = DrawRects(kFirstFrame);
  SVGDocument plain = Parse(kImage);
  CompareBitmapToBitmap(Draw(plain), first, "webp_two_frames_plain", PixelmatchIdentityParams());
  SVGDocument secure = Parse(kImage, SecureStaticSettings());
  CompareBitmapToBitmap(Draw(secure), first, "webp_two_frames_secure_static",
                        PixelmatchIdentityParams());
}

}  // namespace
}  // namespace donner::svg
