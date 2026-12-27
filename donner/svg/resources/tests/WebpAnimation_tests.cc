/// @file
/// Tests for \ref donner::svg::WebpAnimation and \ref donner::svg::WebpFrameDecoder: frame
/// indexing, timing, loop counts, compositing, limits, and malformed input.

#include "donner/svg/resources/WebpAnimation.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/svg/resources/tests/WebpTestFile.h"

namespace donner::svg {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::IsFalse;
using testing::IsNull;
using testing::IsTrue;
using testing::NotNull;
using testing::Optional;
using testing::SizeIs;
using testing::VariantWith;
using tests::MakeAnimatedWebp;
using tests::WebpTestFrame;

using Rgba = std::array<std::uint8_t, 4>;

constexpr Rgba kRed{255, 0, 0, 255};
constexpr Rgba kGreen{0, 255, 0, 255};
constexpr Rgba kBlue{0, 0, 255, 255};
constexpr Rgba kClear{0, 0, 0, 0};

std::variant<WebpAnimation, UrlLoaderError> Parse(std::vector<std::uint8_t> bytes,
                                                  const ImageAnimationLimits& limits = {}) {
  return WebpAnimation::Parse(std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes)),
                              limits);
}

/// Parses \p bytes, which has to succeed.
std::shared_ptr<const WebpAnimation> ParseShared(std::vector<std::uint8_t> bytes) {
  std::variant<WebpAnimation, UrlLoaderError> parsed = Parse(std::move(bytes));
  WebpAnimation* animation = std::get_if<WebpAnimation>(&parsed);
  EXPECT_THAT(animation, NotNull());
  return animation != nullptr ? std::make_shared<const WebpAnimation>(std::move(*animation))
                              : nullptr;
}

testing::Matcher<const std::variant<WebpAnimation, UrlLoaderError>&> HasFrames(std::size_t count) {
  return VariantWith<WebpAnimation>(
      testing::Property("frameCount", &WebpAnimation::frameCount, Eq(count)));
}

std::vector<Rgba> Pixels(const std::vector<std::uint8_t>& canvas) {
  std::vector<Rgba> pixels;
  for (std::size_t i = 0; i + 4 <= canvas.size(); i += 4) {
    pixels.push_back(Rgba{canvas[i], canvas[i + 1], canvas[i + 2], canvas[i + 3]});
  }
  return pixels;
}

/// The canvas after each frame that decodes.
std::vector<std::vector<Rgba>> DecodeAll(std::vector<std::uint8_t> bytes) {
  std::vector<std::vector<Rgba>> canvases;
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(std::move(bytes));
  if (animation != nullptr) {
    const std::unique_ptr<ImageFrameDecoder> decoder = animation->createDecoder({});
    EXPECT_THAT(decoder, NotNull());
    while (decoder != nullptr && decoder->advance()) {
      canvases.push_back(Pixels(decoder->canvas()));
    }
  }
  return canvases;
}

/// The image chunks of a still file whose decode needs more working memory than its size allows.
std::vector<std::uint8_t> ImageThatNeedsTooMuchMemory() {
  std::ifstream input(
      Runfiles::instance().Rlocation(
          "donner/svg/resources/tests/image_loader_corpus/exceeds-working-memory-32x32.webp"),
      std::ios::binary);
  EXPECT_THAT(input.is_open(), IsTrue());
  const std::vector<std::uint8_t> file(std::istreambuf_iterator<char>{input}, {});
  constexpr std::ptrdiff_t kFileHeader = 12;
  return {file.begin() + kFileHeader, file.end()};
}

TEST(WebpAnimationTest, IndexesFramesDelaysAndPlacement) {
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(MakeAnimatedWebp(
      6, 5, 0,
      {{.width = 6, .height = 5, .durationMs = 70},
       {.left = 2, .top = 4, .width = 3, .height = 1, .durationMs = 1234, .blend = true},
       {.left = 4, .top = 0, .width = 1, .height = 2, .clearAfter = true}}));
  ASSERT_THAT(animation, NotNull());
  EXPECT_THAT(animation->size(), Eq(Vector2i(6, 5)));
  const auto frame = [](int left, int top, int width, int height, std::uint32_t delayMs, bool blend,
                        bool clearAfter) {
    return testing::AllOf(
        Field("left", &WebpFrame::left, left), Field("top", &WebpFrame::top, top),
        Field("width", &WebpFrame::width, width), Field("height", &WebpFrame::height, height),
        Field("delayMs", &WebpFrame::delayMs, delayMs), Field("blend", &WebpFrame::blend, blend),
        Field("clearAfter", &WebpFrame::clearAfter, clearAfter));
  };
  EXPECT_THAT(animation->frames(),
              ElementsAre(frame(0, 0, 6, 5, 70, false, false), frame(2, 4, 3, 1, 1234, true, false),
                          frame(4, 0, 1, 2, 100, false, true)));
}

TEST(WebpAnimationTest, ShortDelaysAreShownFor100Milliseconds) {
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(MakeAnimatedWebp(
      1, 1, 0, {{.durationMs = 0}, {.durationMs = 10}, {.durationMs = 11}, {.durationMs = 100}}));
  ASSERT_THAT(animation, NotNull());
  EXPECT_THAT(animation->frames(), ElementsAre(Field("delayMs", &WebpFrame::delayMs, 100u),
                                               Field("delayMs", &WebpFrame::delayMs, 100u),
                                               Field("delayMs", &WebpFrame::delayMs, 11u),
                                               Field("delayMs", &WebpFrame::delayMs, 100u)));
}

TEST(WebpAnimationTest, StoredPlayCountBecomesRepetitions) {
  const auto loopCount = [](std::uint16_t plays) {
    const std::shared_ptr<const WebpAnimation> animation =
        ParseShared(MakeAnimatedWebp(1, 1, plays, {{}, {}}));
    return animation != nullptr ? animation->loopCount() : std::nullopt;
  };
  EXPECT_THAT(loopCount(0), Optional(0));
  EXPECT_THAT(loopCount(1), Eq(std::nullopt));
  EXPECT_THAT(loopCount(2), Optional(1));
  EXPECT_THAT(loopCount(65535), Optional(65534));
}

TEST(WebpAnimationTest, FirstFrameLeavesTheRestOfTheCanvasTransparent) {
  EXPECT_THAT(DecodeAll(MakeAnimatedWebp(
                  4, 3, 0, {{.left = 2, .top = 2, .width = 2, .height = 1, .rgba = kRed}})),
              ElementsAre(ElementsAre(kClear, kClear, kClear, kClear,  //
                                      kClear, kClear, kClear, kClear,  //
                                      kClear, kClear, kRed, kRed)));
}

TEST(WebpAnimationTest, FrameStaysUnlessItIsClearedAfterwards) {
  const auto decode = [](bool clearAfter) {
    return DecodeAll(
        MakeAnimatedWebp(4, 1, 0,
                         {{.width = 4, .rgba = kRed},
                          {.left = 2, .width = 1, .rgba = kGreen, .clearAfter = clearAfter},
                          {.left = 0, .width = 1, .rgba = kBlue}}));
  };
  EXPECT_THAT(decode(false), ElementsAre(ElementsAre(kRed, kRed, kRed, kRed),
                                         ElementsAre(kRed, kRed, kGreen, kRed),
                                         ElementsAre(kBlue, kRed, kGreen, kRed)));
  EXPECT_THAT(decode(true), ElementsAre(ElementsAre(kRed, kRed, kRed, kRed),
                                        ElementsAre(kRed, kRed, kGreen, kRed),
                                        ElementsAre(kBlue, kRed, kClear, kRed)));
}

TEST(WebpAnimationTest, BlendedFrameIsDrawnOverTheCanvasAndOthersReplaceIt) {
  constexpr Rgba kHalfGreen{0, 255, 0, 128};
  const auto secondCanvas = [](Rgba first, Rgba second, bool blend) {
    const std::vector<std::vector<Rgba>> canvases =
        DecodeAll(MakeAnimatedWebp(1, 1, 0, {{.rgba = first}, {.rgba = second, .blend = blend}}));
    return canvases.empty() ? std::vector<Rgba>() : canvases.back();
  };
  EXPECT_THAT(secondCanvas(kRed, kHalfGreen, false), ElementsAre(kHalfGreen));
  EXPECT_THAT(secondCanvas(kRed, kHalfGreen, true), ElementsAre(Rgba{127, 128, 0, 255}));
  EXPECT_THAT(secondCanvas(kRed, kBlue, true), ElementsAre(kBlue));
  EXPECT_THAT(secondCanvas(kRed, {9, 9, 9, 0}, true), ElementsAre(kRed));
  // Alpha 128 over alpha 128 is 1 - (127/255)^2 of 255, or 192, and two thirds of it is the source.
  EXPECT_THAT(secondCanvas({255, 0, 0, 128}, kHalfGreen, true), ElementsAre(Rgba{85, 170, 0, 192}));
  EXPECT_THAT(secondCanvas({9, 9, 9, 0}, kHalfGreen, true), ElementsAre(kHalfGreen));
}

TEST(WebpAnimationTest, RestartDrawsTheSameFramesAgain) {
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(MakeAnimatedWebp(
      2, 1, 0, {{.width = 2, .rgba = kRed}, {.rgba = {0, 0, 255, 128}, .blend = true}}));
  ASSERT_THAT(animation, NotNull());
  const std::unique_ptr<ImageFrameDecoder> decoder = animation->createDecoder({});
  ASSERT_THAT(decoder, NotNull());
  const auto play = [&] {
    std::vector<std::vector<Rgba>> canvases;
    while (decoder->advance()) {
      canvases.push_back(Pixels(decoder->canvas()));
    }
    return canvases;
  };
  const std::vector<std::vector<Rgba>> first = play();
  EXPECT_THAT(first, SizeIs(2));
  EXPECT_THAT(decoder->advance(), IsFalse());
  decoder->restart();
  EXPECT_THAT(play(), testing::ElementsAreArray(first));
}

TEST(WebpAnimationTest, RetainedBytesAreTheCanvasAndTheLargestLaterFrame) {
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(MakeAnimatedWebp(
      10, 10, 0,
      {{.width = 10, .height = 10}, {.width = 2, .height = 3}, {.width = 5, .height = 1}}));
  ASSERT_THAT(animation, NotNull());
  std::vector<std::size_t> requests;
  EXPECT_THAT(animation->createDecoder([&](std::size_t bytes) {
    requests.push_back(bytes);
    return false;
  }),
              IsNull());
  EXPECT_THAT(requests, ElementsAre((10u * 10u + 2u * 3u) * 4u));
}

TEST(WebpAnimationTest, DamagedLaterFrameEndsTheAnimationBeforeIt) {
  std::vector<std::uint8_t> damaged = tests::SolidWebpChunk(1, 1, kGreen);
  // Keep the size of the image and end its data within the prefix codes.
  damaged[4] = 6;
  damaged.resize(8 + 6);
  EXPECT_THAT(DecodeAll(MakeAnimatedWebp(
                  1, 1, 0, {{.rgba = kRed}, {.imageChunks = damaged}, {.rgba = kBlue}})),
              ElementsAre(ElementsAre(kRed)));
}

TEST(WebpAnimationTest, LaterFrameThatNeedsTooMuchMemoryEndsTheAnimationBeforeIt) {
  const std::vector<std::uint8_t> bytes =
      MakeAnimatedWebp(32, 32, 0,
                       {{.width = 32, .height = 32, .rgba = kRed},
                        {.width = 32, .height = 32, .imageChunks = ImageThatNeedsTooMuchMemory()}});
  EXPECT_THAT(DecodeAll(bytes), ElementsAre(testing::Each(kRed)));

  const std::shared_ptr<const WebpAnimation> animation = ParseShared(bytes);
  ASSERT_THAT(animation, NotNull());
  const std::unique_ptr<WebpFrameDecoder> decoder = WebpFrameDecoder::Create(animation, {});
  ASSERT_THAT(decoder, NotNull());
  EXPECT_THAT(decoder->advance(), IsTrue());
  EXPECT_THAT(decoder->workingMemoryRefused(), IsFalse());
  EXPECT_THAT(decoder->advance(), IsFalse());
  EXPECT_THAT(decoder->workingMemoryRefused(), IsTrue());
}

TEST(WebpAnimationLimitsTest, EachLimitEndsAdmission) {
  const std::vector<std::uint8_t> bytes = MakeAnimatedWebp(32, 32, 0, {{}, {}, {}, {}});
  EXPECT_THAT(Parse(bytes), HasFrames(4));

  ImageAnimationLimits frames;
  frames.maxFrames = 3;
  EXPECT_THAT(Parse(bytes, frames), HasFrames(3));

  ImageAnimationLimits duration;
  duration.maxTotalDurationMs = 299;
  EXPECT_THAT(Parse(bytes, duration), HasFrames(2));

  ImageAnimationLimits work;
  work.maxDecodedBytesPerPass = 32u * 32u * 4u * 3u;
  EXPECT_THAT(Parse(bytes, work), HasFrames(3));

  ImageAnimationLimits dimension;
  dimension.maxDimension = 31;
  EXPECT_THAT(Parse(bytes, dimension),
              VariantWith<UrlLoaderError>(UrlLoaderError::ResourceTooLarge));
}

TEST(WebpAnimationLimitsTest, FrameWorkIsTheCanvasOr128TimesTheEncodedSize) {
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(
      MakeAnimatedWebp(32, 32, 0,
                       {{.width = 32, .height = 32, .rgba = kRed},
                        {.imageChunks = tests::PaddedSolidWebpChunk(1, 1, kGreen, 32)},
                        {.imageChunks = tests::PaddedSolidWebpChunk(1, 1, kGreen, 34)},
                        {.imageChunks = tests::PaddedSolidWebpChunk(1, 1, kGreen, 1024)}}));
  ASSERT_THAT(animation, NotNull());
  EXPECT_THAT((std::array{animation->frameWorkBytes(0), animation->frameWorkBytes(1),
                          animation->frameWorkBytes(2), animation->frameWorkBytes(3)}),
              ElementsAre(32u * 32u * 4u, 32u * 128u, 34u * 128u, 1024u * 128u));
}

TEST(WebpAnimationLimitsTest, WorkPerPassCountsTheEncodedSizeOfEachFrame) {
  const std::vector<std::uint8_t> bytes = MakeAnimatedWebp(
      8, 8, 0,
      std::vector<WebpTestFrame>(
          6,
          {.width = 8, .height = 8, .imageChunks = tests::PaddedSolidWebpChunk(8, 8, kRed, 1024)}));
  ImageAnimationLimits limits;
  limits.maxDecodedBytesPerPass = 4u * 1024u * 128u;
  EXPECT_THAT(Parse(bytes, limits), HasFrames(4));
  EXPECT_THAT(Parse(bytes), HasFrames(6));
}

TEST(WebpAnimationLimitsTest, FirstFrameIsAdmittedWhateverItsDuration) {
  ImageAnimationLimits limits;
  limits.maxTotalDurationMs = 50;
  EXPECT_THAT(Parse(MakeAnimatedWebp(1, 1, 0, {{}, {}}), limits), HasFrames(1));
}

TEST(WebpAnimationLimitsTest, IndexHoldsEveryFrameTheDefaultLimitsAdmit) {
  const std::size_t most = ImageAnimationLimits().maxFrames;
  const auto withFrames = [](std::size_t count) {
    return MakeAnimatedWebp(1, 1, 0, std::vector<WebpTestFrame>(count));
  };
  EXPECT_THAT(Parse(withFrames(most)), HasFrames(most));
  EXPECT_THAT(Parse(withFrames(most + 1)), HasFrames(most));
}

TEST(WebpAnimationLimitsTest, TooManyFramesForTheIndexLeaveTheFirst) {
  std::vector<WebpTestFrame> frames(ImageAnimationLimits().maxFrames * 2);
  frames[0].rgba = kRed;
  EXPECT_THAT(DecodeAll(MakeAnimatedWebp(1, 1, 0, frames)), ElementsAre(ElementsAre(kRed)));
}

TEST(WebpAnimationLimitsTest, TooManyOtherChunksForTheIndexLeaveTheFirstFrame) {
  const std::vector<WebpTestFrame> frames = {{.rgba = kRed}, {.rgba = kBlue}};
  EXPECT_THAT(DecodeAll(MakeAnimatedWebp(1, 1, 0, frames, 100)),
              ElementsAre(ElementsAre(kRed), ElementsAre(kBlue)));
  EXPECT_THAT(DecodeAll(MakeAnimatedWebp(1, 1, 0, frames, 20000)), ElementsAre(ElementsAre(kRed)));
}

TEST(WebpAnimationMalformedTest, EveryTruncationIsCorrupt) {
  const std::vector<std::uint8_t> bytes = MakeAnimatedWebp(2, 2, 0, {{}, {}});
  for (std::size_t size = 0; size < bytes.size(); ++size) {
    EXPECT_THAT(Parse({bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size)}),
                VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt))
        << size;
  }
}

TEST(WebpAnimationMalformedTest, FramesOutsideTheCanvasAndFilesWithoutFramesAreCorrupt) {
  EXPECT_THAT(Parse(MakeAnimatedWebp(2, 2, 0, {{}, {.left = 2}})),
              VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt));
  EXPECT_THAT(Parse(MakeAnimatedWebp(2, 2, 0, {})),
              VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt));
  EXPECT_THAT(WebpAnimation::Parse(nullptr),
              VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt));
}

}  // namespace
}  // namespace donner::svg
