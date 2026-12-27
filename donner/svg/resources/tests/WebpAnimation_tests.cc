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
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/RendererImage.h"
#include "donner/svg/resources/tests/WebpTestFile.h"

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::PixelmatchIdentityParams;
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

RendererBitmap MakeBitmap(Vector2i size, std::vector<std::uint8_t> pixels) {
  return RendererBitmap{
      .dimensions = size,
      .pixels = std::move(pixels),
      .rowBytes = static_cast<std::size_t>(size.x) * 4u,
      .alphaType = AlphaType::Unpremultiplied,
  };
}

RendererBitmap MakeBitmap(Vector2i size, std::initializer_list<Rgba> pixels) {
  std::vector<std::uint8_t> bytes;
  bytes.reserve(pixels.size() * 4u);
  for (const Rgba& pixel : pixels) {
    bytes.insert(bytes.end(), pixel.begin(), pixel.end());
  }
  return MakeBitmap(size, std::move(bytes));
}

RendererBitmap SolidBitmap(Vector2i size, Rgba color) {
  std::vector<std::uint8_t> bytes;
  const std::size_t count = static_cast<std::size_t>(size.x) * static_cast<std::size_t>(size.y);
  bytes.reserve(count * 4u);
  for (std::size_t i = 0; i < count; ++i) {
    bytes.insert(bytes.end(), color.begin(), color.end());
  }
  return MakeBitmap(size, std::move(bytes));
}

/// The canvas bitmap after each frame that decodes.
std::vector<RendererBitmap> DecodeAll(std::vector<std::uint8_t> bytes) {
  std::vector<RendererBitmap> canvases;
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(std::move(bytes));
  if (animation != nullptr) {
    const std::unique_ptr<ImageFrameDecoder> decoder = animation->createDecoder({});
    EXPECT_THAT(decoder, NotNull());
    while (decoder != nullptr && decoder->advance()) {
      canvases.push_back(MakeBitmap(animation->size(), decoder->canvas()));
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
  const std::vector<RendererBitmap> canvases = DecodeAll(MakeAnimatedWebp(
      4, 3, 0, {{.left = 2, .top = 2, .width = 2, .height = 1, .rgba = kRed}}));
  ASSERT_THAT(canvases, SizeIs(1));
  CompareBitmapToBitmap(canvases[0],
                        MakeBitmap({4, 3}, {kClear, kClear, kClear, kClear,  //
                                            kClear, kClear, kClear, kClear,  //
                                            kClear, kClear, kRed, kRed}),
                        "webp-first-frame-transparent", PixelmatchIdentityParams());
}

TEST(WebpAnimationTest, FrameStaysUnlessItIsClearedAfterwards) {
  const auto decode = [](bool clearAfter) {
    return DecodeAll(
        MakeAnimatedWebp(4, 1, 0,
                         {{.width = 4, .rgba = kRed},
                          {.left = 2, .width = 1, .rgba = kGreen, .clearAfter = clearAfter},
                          {.left = 0, .width = 1, .rgba = kBlue}}));
  };
  const std::vector<RendererBitmap> kept = decode(false);
  ASSERT_THAT(kept, SizeIs(3));
  CompareBitmapToBitmap(kept[0], MakeBitmap({4, 1}, {kRed, kRed, kRed, kRed}), "webp-keep-0",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(kept[1], MakeBitmap({4, 1}, {kRed, kRed, kGreen, kRed}), "webp-keep-1",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(kept[2], MakeBitmap({4, 1}, {kBlue, kRed, kGreen, kRed}), "webp-keep-2",
                        PixelmatchIdentityParams());

  const std::vector<RendererBitmap> cleared = decode(true);
  ASSERT_THAT(cleared, SizeIs(3));
  CompareBitmapToBitmap(cleared[0], MakeBitmap({4, 1}, {kRed, kRed, kRed, kRed}), "webp-clear-0",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(cleared[1], MakeBitmap({4, 1}, {kRed, kRed, kGreen, kRed}), "webp-clear-1",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(cleared[2], MakeBitmap({4, 1}, {kBlue, kRed, kClear, kRed}), "webp-clear-2",
                        PixelmatchIdentityParams());
}

TEST(WebpAnimationTest, BlendedFrameIsDrawnOverTheCanvasAndOthersReplaceIt) {
  constexpr Rgba kHalfGreen{0, 255, 0, 128};
  struct Case {
    const char* label;
    Rgba first;
    Rgba second;
    bool blend;
    Rgba expected;
  };
  const Case cases[] = {
      {"replace-half-green", kRed, kHalfGreen, false, kHalfGreen},
      {"blend-half-green-over-red", kRed, kHalfGreen, true, {127, 128, 0, 255}},
      {"blend-opaque-blue-over-red", kRed, kBlue, true, kBlue},
      {"blend-transparent-over-red", kRed, {9, 9, 9, 0}, true, kRed},
      // Alpha 128 over alpha 128 is 1 - (127/255)^2 of 255, or 192, and two thirds is the source.
      {"blend-half-green-over-half-red", {255, 0, 0, 128}, kHalfGreen, true, {85, 170, 0, 192}},
      {"blend-half-green-over-transparent", {9, 9, 9, 0}, kHalfGreen, true, kHalfGreen},
  };
  for (const Case& testCase : cases) {
    const std::vector<RendererBitmap> canvases = DecodeAll(MakeAnimatedWebp(
        1, 1, 0, {{.rgba = testCase.first}, {.rgba = testCase.second, .blend = testCase.blend}}));
    ASSERT_THAT(canvases, SizeIs(2)) << testCase.label;
    CompareBitmapToBitmap(canvases[1], MakeBitmap({1, 1}, {testCase.expected}), testCase.label,
                          PixelmatchIdentityParams());
  }
}

TEST(WebpAnimationTest, RestartDrawsTheSameFramesAgain) {
  const std::shared_ptr<const WebpAnimation> animation = ParseShared(MakeAnimatedWebp(
      2, 1, 0, {{.width = 2, .rgba = kRed}, {.rgba = {0, 0, 255, 128}, .blend = true}}));
  ASSERT_THAT(animation, NotNull());
  const std::unique_ptr<ImageFrameDecoder> decoder = animation->createDecoder({});
  ASSERT_THAT(decoder, NotNull());
  const auto play = [&] {
    std::vector<RendererBitmap> canvases;
    while (decoder->advance()) {
      canvases.push_back(MakeBitmap(animation->size(), decoder->canvas()));
    }
    return canvases;
  };
  const std::vector<RendererBitmap> first = play();
  ASSERT_THAT(first, SizeIs(2));
  EXPECT_THAT(decoder->advance(), IsFalse());
  decoder->restart();
  const std::vector<RendererBitmap> second = play();
  ASSERT_THAT(second, SizeIs(2));
  CompareBitmapToBitmap(second[0], first[0], "webp-restart-0", PixelmatchIdentityParams());
  CompareBitmapToBitmap(second[1], first[1], "webp-restart-1", PixelmatchIdentityParams());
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
  const std::vector<RendererBitmap> canvases = DecodeAll(
      MakeAnimatedWebp(1, 1, 0, {{.rgba = kRed}, {.imageChunks = damaged}, {.rgba = kBlue}}));
  ASSERT_THAT(canvases, SizeIs(1));
  CompareBitmapToBitmap(canvases[0], MakeBitmap({1, 1}, {kRed}), "webp-damaged-later-frame",
                        PixelmatchIdentityParams());
}

TEST(WebpAnimationTest, LaterFrameThatNeedsTooMuchMemoryEndsTheAnimationBeforeIt) {
  const std::vector<std::uint8_t> bytes =
      MakeAnimatedWebp(32, 32, 0,
                       {{.width = 32, .height = 32, .rgba = kRed},
                        {.width = 32, .height = 32, .imageChunks = ImageThatNeedsTooMuchMemory()}});
  const std::vector<RendererBitmap> canvases = DecodeAll(bytes);
  ASSERT_THAT(canvases, SizeIs(1));
  CompareBitmapToBitmap(canvases[0], SolidBitmap({32, 32}, kRed), "webp-later-frame-oom",
                        PixelmatchIdentityParams());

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
  const std::vector<RendererBitmap> canvases = DecodeAll(MakeAnimatedWebp(1, 1, 0, frames));
  ASSERT_THAT(canvases, SizeIs(1));
  CompareBitmapToBitmap(canvases[0], MakeBitmap({1, 1}, {kRed}), "webp-too-many-frames",
                        PixelmatchIdentityParams());
}

TEST(WebpAnimationLimitsTest, TooManyOtherChunksForTheIndexLeaveTheFirstFrame) {
  const std::vector<WebpTestFrame> frames = {{.rgba = kRed}, {.rgba = kBlue}};
  const std::vector<RendererBitmap> accepted = DecodeAll(MakeAnimatedWebp(1, 1, 0, frames, 100));
  ASSERT_THAT(accepted, SizeIs(2));
  CompareBitmapToBitmap(accepted[0], MakeBitmap({1, 1}, {kRed}), "webp-other-chunks-ok-0",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(accepted[1], MakeBitmap({1, 1}, {kBlue}), "webp-other-chunks-ok-1",
                        PixelmatchIdentityParams());

  const std::vector<RendererBitmap> limited = DecodeAll(MakeAnimatedWebp(1, 1, 0, frames, 20000));
  ASSERT_THAT(limited, SizeIs(1));
  CompareBitmapToBitmap(limited[0], MakeBitmap({1, 1}, {kRed}), "webp-other-chunks-limit",
                        PixelmatchIdentityParams());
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
