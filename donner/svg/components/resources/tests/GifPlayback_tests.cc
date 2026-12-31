/// @file
/// Unit tests for animated GIF and WebP `<image>` timing, loop counts, truncated-frame stopping,
/// per-draw decode budgeting, and non-latching document-family byte reservations.

#include "donner/svg/components/resources/GifPlayback.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVG.h"
#include "donner/svg/SVGImageElement.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/renderer/GifEncoder.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/resources/GifAnimation.h"
#include "donner/svg/resources/ImageLoader.h"
#include "donner/svg/resources/tests/WebpTestFile.h"

namespace donner::svg::components {
namespace {

using testing::DoubleEq;
using testing::ElementsAre;
using testing::Eq;
using testing::Gt;
using testing::IsFalse;
using testing::IsTrue;
using testing::NotNull;
using testing::Optional;

std::vector<uint8_t> SolidRgba(int width, int height, std::array<uint8_t, 4> rgba) {
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
  for (size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i] = rgba[0];
    pixels[i + 1] = rgba[1];
    pixels[i + 2] = rgba[2];
    pixels[i + 3] = rgba[3];
  }
  return pixels;
}

std::vector<uint8_t> MakeEncodedGif(int width, int height,
                                    const std::vector<std::array<uint8_t, 4>>& colors,
                                    const std::vector<uint16_t>& delaysCs, uint16_t loopCount) {
  GifEncoder encoder({.width = width, .height = height, .loopCount = loopCount});
  for (size_t i = 0; i < colors.size(); ++i) {
    const std::vector<uint8_t> pixels = SolidRgba(width, height, colors[i]);
    EXPECT_TRUE(encoder.addFrame(pixels, 0, delaysCs[i]));
  }
  return encoder.finish();
}

std::vector<uint8_t> PackNineBitLzw(const std::vector<uint16_t>& codes) {
  std::vector<uint8_t> packed;
  uint32_t bits = 0;
  int bitCount = 0;
  for (const uint16_t code : codes) {
    bits |= static_cast<uint32_t>(code) << bitCount;
    bitCount += 9;
    while (bitCount >= 8) {
      packed.push_back(static_cast<uint8_t>(bits & 0xFF));
      bits >>= 8;
      bitCount -= 8;
    }
  }
  if (bitCount > 0) {
    packed.push_back(static_cast<uint8_t>(bits & 0xFF));
  }
  std::vector<uint8_t> data = {8};  // minimum code size 8 (clear=256, eoi=257).
  for (size_t offset = 0; offset < packed.size(); offset += 255) {
    const size_t length = std::min<size_t>(255, packed.size() - offset);
    data.push_back(static_cast<uint8_t>(length));
    data.insert(data.end(), packed.begin() + static_cast<std::ptrdiff_t>(offset),
                packed.begin() + static_cast<std::ptrdiff_t>(offset + length));
  }
  data.push_back(0);
  return data;
}

/// Build a hand-crafted GIF with optional Netscape loop extension and optional truncated last
/// frame LZW data.
std::vector<uint8_t> MakeCustomGif(int frameCount, uint16_t delayCs,
                                   std::optional<uint16_t> loopCount, bool truncateLastFrame) {
  std::vector<uint8_t> out = {'G', 'I', 'F', '8', '9', 'a'};
  // 2x2 logical screen, global color table of 4 entries (size field = 1 -> 2^(1+1) = 4).
  out.insert(out.end(), {2, 0, 2, 0, 0x81, 0, 0});
  // Global palette: 0=red, 1=green, 2=blue, 3=yellow.
  out.insert(out.end(), {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0});

  if (loopCount.has_value()) {
    out.insert(out.end(), {0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
                           0x03, 0x01, static_cast<uint8_t>(*loopCount & 0xFF),
                           static_cast<uint8_t>((*loopCount >> 8) & 0xFF), 0x00});
  }

  for (int i = 0; i < frameCount; ++i) {
    // Graphic Control Extension.
    out.insert(out.end(), {0x21, 0xF9, 0x04, 0x00, static_cast<uint8_t>(delayCs & 0xFF),
                           static_cast<uint8_t>((delayCs >> 8) & 0xFF), 0x00, 0x00});
    // Image descriptor: 2x2 at (0, 0), no local color table.
    out.insert(out.end(), {0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0x00});
    const uint16_t colorIndex = static_cast<uint16_t>(i % 4);
    const int pixelCount = (truncateLastFrame && i == frameCount - 1) ? 1 : 4;
    std::vector<uint16_t> codes;
    for (int p = 0; p < pixelCount; ++p) {
      codes.push_back(256);  // Clear code before every literal so code width stays 9 bits.
      codes.push_back(colorIndex);
    }
    codes.push_back(257);  // End of information.
    const std::vector<uint8_t> lzw = PackNineBitLzw(codes);
    out.insert(out.end(), lzw.begin(), lzw.end());
  }
  out.push_back(0x3B);
  return out;
}

SVGDocument ParseGifDocument(const std::vector<uint8_t>& gifBytes,
                             SVGDocument::Settings settings = {}) {
  const std::string uri = "data:image/gif;base64," + EncodeBase64Data(gifBytes);
  const std::string svg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\">"
      "<image id=\"img\" x=\"0\" y=\"0\" width=\"4\" height=\"4\" href=\"" +
      uri + "\"/></svg>";
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(svg, warnings, {}, std::move(settings));
  EXPECT_FALSE(parsed.hasError());
  return std::move(parsed.result());
}

TEST(GifPlaybackTest, ElapsedMillisecondsRoundsExactDoubleBoundaries) {
  EXPECT_THAT(ElapsedGifMilliseconds(-1.0), Eq(0u));
  EXPECT_THAT(ElapsedGifMilliseconds(0.0), Eq(0u));
  EXPECT_THAT(ElapsedGifMilliseconds(std::numeric_limits<double>::quiet_NaN()), Eq(0u));
  EXPECT_THAT(ElapsedGifMilliseconds(std::numeric_limits<double>::infinity()), Eq(0u));

  // Values whose naive `floor(seconds * 1000.0)` underflows by 1 ms in IEEE-754.
  for (const uint64_t ms : {uint64_t{10}, uint64_t{290}, uint64_t{1001}, uint64_t{599999}}) {
    const double exact = static_cast<double>(ms) / 1000.0;
    EXPECT_THAT(ElapsedGifMilliseconds(exact), Eq(ms));
    const double justBefore = std::nextafter(exact, -std::numeric_limits<double>::infinity());
    EXPECT_THAT(ElapsedGifMilliseconds(justBefore), Eq(ms - 1));
  }

  // Huge timestamps saturate safely without UB.
  EXPECT_THAT(ElapsedGifMilliseconds(1e30), Eq(std::numeric_limits<uint64_t>::max()));
}

TEST(GifPlaybackTest, LoopCountSemanticsAndFinalFrameHold) {
  // Absent loop extension: plays once (1 play) and holds last frame.
  {
    auto bytes = std::make_shared<const std::vector<uint8_t>>(
        MakeCustomGif(/*frameCount=*/3, /*delayCs=*/10, /*loopCount=*/std::nullopt, false));
    auto anim = GifAnimation::Parse(bytes);
    ASSERT_TRUE(anim.has_value());
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.0), Eq(0u));
    EXPECT_THAT(NextGifFrameTime(*anim, 3, 0.0), Optional(DoubleEq(0.1)));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.1), Eq(1u));
    EXPECT_THAT(NextGifFrameTime(*anim, 3, 0.1), Optional(DoubleEq(0.2)));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.2), Eq(2u));
    EXPECT_THAT(NextGifFrameTime(*anim, 3, 0.2), Eq(std::nullopt));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 10.0), Eq(2u));
  }

  // Positive Netscape loop count N=2 plays N+1=3 times (total cycle 0.3s, final hold at 0.8s).
  {
    auto bytes = std::make_shared<const std::vector<uint8_t>>(
        MakeCustomGif(/*frameCount=*/3, /*delayCs=*/10, /*loopCount=*/uint16_t{2}, false));
    auto anim = GifAnimation::Parse(bytes);
    ASSERT_TRUE(anim.has_value());
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.29), Eq(2u));
    EXPECT_THAT(NextGifFrameTime(*anim, 3, 0.29), Optional(DoubleEq(0.3)));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.3), Eq(0u));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.7), Eq(1u));
    EXPECT_THAT(NextGifFrameTime(*anim, 3, 0.7), Optional(DoubleEq(0.8)));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 0.8), Eq(2u));
    EXPECT_THAT(NextGifFrameTime(*anim, 3, 0.8), Eq(std::nullopt));
    EXPECT_THAT(SelectGifFrame(*anim, 3, 50.0), Eq(2u));
  }

  // Loop count 0 repeats forever.
  {
    auto bytes = std::make_shared<const std::vector<uint8_t>>(
        MakeCustomGif(/*frameCount=*/2, /*delayCs=*/29, /*loopCount=*/uint16_t{0}, false));
    auto anim = GifAnimation::Parse(bytes);
    ASSERT_TRUE(anim.has_value());
    EXPECT_THAT(SelectGifFrame(*anim, 2, 0.29), Eq(1u));
    EXPECT_THAT(NextGifFrameTime(*anim, 2, 0.29), Optional(DoubleEq(0.58)));
    EXPECT_THAT(SelectGifFrame(*anim, 2, 0.58), Eq(0u));
    EXPECT_THAT(NextGifFrameTime(*anim, 2, 58.0), Optional(DoubleEq(58.29)));
  }
}

TEST(GifPlaybackTest, TruncatedLzwFrameStopsBeforeIncompleteFrameAndHoldsLastComplete) {
  const std::vector<uint8_t> bytes =
      MakeCustomGif(/*frameCount=*/3, /*delayCs=*/10, /*loopCount=*/std::nullopt,
                    /*truncateLastFrame=*/true);
  SVGDocument document = ParseGifDocument(bytes);
  Renderer renderer;
  renderer.draw(document);

  const Entity imgEntity = document.querySelector("#img")->entityHandle().entity();
  auto& loaded = document.registry().get<LoadedImageComponent>(imgEntity);
  ASSERT_THAT(loaded.gifPlayback().playableFrameCount, Eq(3u));

  // Seeking to frame 2 hits the truncated LZW stream and clamps playableFrameCount to 2 (frames
  // 0,1).
  EXPECT_TRUE(AdvanceAnimatedImagesForDraw(document.registry(), 0.25));
  EXPECT_THAT(loaded.gifPlayback().playableFrameCount, Eq(2u));
  EXPECT_THAT(loaded.gifPlayback().displayedFrame, Eq(1u));
  EXPECT_THAT(loaded.gifPlayback().caughtUp, IsTrue());
  // Frame 1 is green (0, 255, 0, 255).
  ASSERT_THAT(loaded.image->data.size(), Eq(16u));
  EXPECT_THAT(loaded.image->data[0], Eq(0));
  EXPECT_THAT(loaded.image->data[1], Eq(255));
  EXPECT_THAT(loaded.image->data[2], Eq(0));
  // With 2 playable frames and no loop extension, frame 1 is now the final held frame.
  EXPECT_THAT(NextAnimatedImageFrameTime(document.registry(), 0.25), Eq(std::nullopt));
}

TEST(GifPlaybackTest, PerDrawDecodeBudgetCatchesUpAcrossMultipleDraws) {
  static_assert(kDefaultMaxGifDecodeBytesPerDraw == 64u * 1024u * 1024u);

  const std::vector<uint8_t> bytes = MakeEncodedGif(4, 4,
                                                    {{255, 0, 0, 255},
                                                     {0, 255, 0, 255},
                                                     {0, 0, 255, 255},
                                                     {255, 255, 0, 255},
                                                     {0, 255, 255, 255}},
                                                    {10, 10, 10, 10, 10}, 0);
  SVGDocument document = ParseGifDocument(bytes);
  Renderer renderer;
  renderer.draw(document);

  const Entity imgEntity = document.querySelector("#img")->entityHandle().entity();
  const auto& loaded = document.registry().get<LoadedImageComponent>(imgEntity);
  const std::size_t canvasBytes = 4u * 4u * 4u;  // 64 bytes per frame.

  // Target frame 4 (t=0.45s) with budget of 2 canvases per draw.
  // Draw 1: decodes frame 0 + frame 1 -> displays frame 1, not yet caught up.
  EXPECT_TRUE(AdvanceAnimatedImagesForDraw(document.registry(), 0.45, canvasBytes * 2u));
  EXPECT_THAT(loaded.gifPlayback().displayedFrame, Eq(1u));
  EXPECT_THAT(loaded.gifPlayback().caughtUp, IsFalse());
  EXPECT_THAT(NextAnimatedImageFrameTime(document.registry(), 0.45), Optional(DoubleEq(0.45)));

  document.registry().clear<DirtyFlagsComponent>();
  ReMarkUncaughtAnimatedImages(document.registry());
  EXPECT_THAT(document.hasPendingRenderInvalidation(), IsTrue());

  // Draw 2: decodes frame 2 + frame 3 -> displays frame 3, still not caught up.
  EXPECT_TRUE(AdvanceAnimatedImagesForDraw(document.registry(), 0.45, canvasBytes * 2u));
  EXPECT_THAT(loaded.gifPlayback().displayedFrame, Eq(3u));
  EXPECT_THAT(loaded.gifPlayback().caughtUp, IsFalse());

  // Draw 3: decodes frame 4 -> caught up!
  EXPECT_TRUE(AdvanceAnimatedImagesForDraw(document.registry(), 0.45, canvasBytes * 2u));
  EXPECT_THAT(loaded.gifPlayback().displayedFrame, Eq(4u));
  EXPECT_THAT(loaded.gifPlayback().caughtUp, IsTrue());
  EXPECT_THAT(NextAnimatedImageFrameTime(document.registry(), 0.45), Optional(DoubleEq(0.5)));

  // Backward seek to frame 1 (t=0.15s) restarts cleanly.
  EXPECT_TRUE(AdvanceAnimatedImagesForDraw(document.registry(), 0.15, canvasBytes * 4u));
  EXPECT_THAT(loaded.gifPlayback().displayedFrame, Eq(1u));
  EXPECT_THAT(loaded.gifPlayback().caughtUp, IsTrue());
}

/// Twelve frames of 1024 encoded bytes each, which count 128 KiB, on a canvas of 256 bytes. The
/// limit for one draw is the work of four of them.
TEST(WebpPlaybackTest, OneDrawDecodesFourFramesWhenTheirEncodedSizeReachesItsLimit) {
  if (!ImageLoader::IsWebpBuiltIn()) {
    GTEST_SKIP() << "This build does not decode WebP";
  }
  constexpr std::size_t kFourFrames = 4u * 1024u * 128u;
  const std::vector<uint8_t> webp = tests::MakeAnimatedWebp(
      8, 8, 0,
      std::vector<tests::WebpTestFrame>(
          12, {.width = 8,
               .height = 8,
               .imageChunks = tests::PaddedSolidWebpChunk(8, 8, {255, 0, 0, 255}, 1024)}));
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8'>"
      "<image id='img' width='8' height='8' href='data:image/webp;base64," +
          EncodeBase64Data(webp) + "'/></svg>",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed.result());
  Renderer renderer;
  renderer.draw(document);
  const Entity image = document.querySelector("#img")->entityHandle().entity();
  const auto framesShown = [&](double seconds) {
    std::vector<std::size_t> shown;
    for (int draw = 0; draw < 3; ++draw) {
      AdvanceAnimatedImagesForDraw(document.registry(), seconds, kFourFrames);
      shown.push_back(
          document.registry().get<LoadedImageComponent>(image).gifPlayback().displayedFrame);
    }
    return shown;
  };
  EXPECT_THAT(framesShown(1.15), ElementsAre(3u, 7u, 11u));
  // One frame back starts again at the first frame.
  EXPECT_THAT(framesShown(1.05), ElementsAre(3u, 7u, 10u));
}

TEST(GifPlaybackTest, NonLatchingFamilyBudgetReservationsAndFullRelease) {
  const std::vector<uint8_t> bytes =
      MakeEncodedGif(4, 4, {{255, 0, 0, 255}, {0, 255, 0, 255}}, {10, 10}, 0);
  auto sharedBytes = std::make_shared<const std::vector<uint8_t>>(bytes);
  auto parsedAnim = GifAnimation::Parse(sharedBytes);
  ASSERT_TRUE(parsedAnim.has_value());
  const std::size_t staticBytes = 4u * 4u * 4u;
  const std::size_t heldBytes = parsedAnim->heldBytes();
  const std::size_t retainedBytes = *parsedAnim->retainedBytes();

  // Case 1: Budget fits static + held + retained; verify exact accounting and full release on
  // setHref / removal.
  {
    auto budget = std::make_shared<DocumentResourceFamilyBudget>();
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = budget;
    SVGDocument document = ParseGifDocument(bytes, std::move(settings));
    Renderer renderer;
    renderer.draw(document);

    EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage),
                Eq(staticBytes + heldBytes));

    document.setTime(0.15);
    renderer.draw(document);
    EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage),
                Eq(staticBytes + heldBytes + retainedBytes));
    EXPECT_THAT(budget->securityStats().rejected, IsFalse());

    // Replacing href drops LoadedImageComponent and returns all decoded-image bytes to zero.
    document.querySelector("#img")->cast<SVGImageElement>().setHref("");
    EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage), Eq(0u));
  }

  // Case 2: Budget fits static frame 0 only (cannot fit heldBytes): image still loads statically
  // and family budget is NOT latched rejected.
  {
    DocumentResourceFamilyBudget::Limits limits;
    limits.decodedImageBytes = staticBytes;
    auto budget = std::make_shared<DocumentResourceFamilyBudget>(limits);
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = budget;
    SVGDocument document = ParseGifDocument(bytes, std::move(settings));
    Renderer renderer;
    renderer.draw(document);

    const Entity imgEntity = document.querySelector("#img")->entityHandle().entity();
    const auto& loaded = document.registry().get<LoadedImageComponent>(imgEntity);
    ASSERT_TRUE(loaded.image.has_value());
    EXPECT_THAT(loaded.image->animation, testing::IsNull());
    EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage),
                Eq(staticBytes));
    EXPECT_THAT(budget->securityStats().rejected, IsFalse());
  }

  // Case 3: Budget fits static + heldBytes, but NOT retainedBytes: first frame stays visible,
  // decoder creation is refused without latching family budget rejected.
  {
    DocumentResourceFamilyBudget::Limits limits;
    limits.decodedImageBytes = staticBytes + heldBytes;
    auto budget = std::make_shared<DocumentResourceFamilyBudget>(limits);
    SVGDocument::Settings settings;
    settings.resourceFamilyBudget = budget;
    SVGDocument document = ParseGifDocument(bytes, std::move(settings));
    Renderer renderer;
    renderer.draw(document);

    document.setTime(0.15);
    renderer.draw(document);
    const Entity imgEntity = document.querySelector("#img")->entityHandle().entity();
    const auto& loaded = document.registry().get<LoadedImageComponent>(imgEntity);
    EXPECT_THAT(loaded.gifPlayback().displayedFrame, Eq(0u));
    EXPECT_THAT(loaded.gifPlayback().decoderRefused, IsTrue());
    EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage),
                Eq(staticBytes + heldBytes));
    EXPECT_THAT(budget->securityStats().rejected, IsFalse());
    EXPECT_THAT(AnimationSystem().nextAnimationFrameTime(document.registry()), Eq(std::nullopt));
  }
}

class FakeLottieImageInstance final : public LottieImageInstance {
public:
  Vector2d size() const override { return Vector2d(64.0, 48.0); }
  double durationSeconds() const override { return 1.0; }
  double frameRate() const override { return 10.0; }
  double inPoint() const override { return 0.0; }
  double outPoint() const override { return 10.0; }
  double frameAtTime(double seconds) const override { return seconds * 10.0; }
  std::optional<double> nextFrameTime(double seconds) const override {
    if (seconds >= 1.0) {
      return std::nullopt;
    }
    return seconds + 0.1;
  }
  std::size_t retainedBytes() const override { return 256u; }
  bool render(RendererInterface&, const Box2d&, double) const override { return true; }
};

TEST(GifPlaybackTest, SyncsLottieImageClockRespectsSecureStaticAndReleasesBudget) {
  auto budget = std::make_shared<DocumentResourceFamilyBudget>();
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = budget;
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg' width='64' height='48'>"
      "<image id='l' width='64' height='48' href='data:application/lottie+json;base64,e30='/>"
      "</svg>",
      warnings, {}, std::move(settings));
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed.result());
  const Entity imgEntity = document.querySelector("#l")->entityHandle().entity();
  auto reservation = DecodedImageReservation::Create(budget, 256u);
  ASSERT_THAT(reservation, testing::NotNull());
  document.registry().emplace<LoadedLottieImageComponent>(
      imgEntity, std::make_shared<FakeLottieImageInstance>(), std::move(reservation));
  EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage), Eq(256u));

  const auto& initial = document.registry().get<LoadedLottieImageComponent>(imgEntity);
  const std::uint64_t initialRev = initial.revision();
  EXPECT_THAT(NextAnimatedImageFrameTime(document.registry(), 0.2), Optional(DoubleEq(0.3)));

  MarkAnimatedImagesAtTime(document.registry(), 0.2);
  EXPECT_TRUE(document.registry().all_of<DirtyFlagsComponent>(imgEntity));
  EXPECT_TRUE(AdvanceAnimatedImagesForDraw(document.registry(), 0.2));
  const auto& advanced = document.registry().get<LoadedLottieImageComponent>(imgEntity);
  EXPECT_THAT(advanced.displayedFrame, DoubleEq(2.0));
  EXPECT_THAT(advanced.targetTimeSeconds, DoubleEq(0.2));
  EXPECT_NE(advanced.revision(), initialRev);

  document.registry().remove<DirtyFlagsComponent>(imgEntity);
  RestartAnimatedImages(document.registry());
  EXPECT_TRUE(document.registry().all_of<DirtyFlagsComponent>(imgEntity));

  document.registry().ctx().get<ResourceManagerContext>().setProcessingMode(
      ProcessingMode::SecureStatic);
  document.registry().remove<DirtyFlagsComponent>(imgEntity);
  MarkAnimatedImagesAtTime(document.registry(), 0.5);
  EXPECT_FALSE(document.registry().all_of<DirtyFlagsComponent>(imgEntity));
  EXPECT_FALSE(AdvanceAnimatedImagesForDraw(document.registry(), 0.5));
  EXPECT_THAT(NextAnimatedImageFrameTime(document.registry(), 0.2), Eq(std::nullopt));

  document.querySelector("#l")->cast<SVGImageElement>().setHref("");
  EXPECT_THAT(budget->retainedBytes(DocumentResourceFamilyBudget::Kind::DecodedImage), Eq(0u));
}

}  // namespace
}  // namespace donner::svg::components
