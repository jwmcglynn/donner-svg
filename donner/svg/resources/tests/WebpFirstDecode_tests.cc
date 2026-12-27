/// @file
/// Several threads decode the first WebP images of a process at once, and each gets the right
/// pixels. It is the only test in its program, so that no other test decodes one before it. Also
/// runs under ThreadSanitizer, as `ci_tsan_webp_first_decode_tests`; libwebp hides its own
/// first-use writes from it, so neither run shows whether they are locked.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <latch>
#include <optional>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "donner/svg/resources/ImageLoader.h"
#include "donner/svg/resources/NullResourceLoader.h"

namespace donner::svg {
namespace {

/// 1x1 lossless, rgba(255, 0, 0, 128).
constexpr std::string_view kLossless =
    "data:image/webp;base64,UklGRhwAAABXRUJQVlA4TA8AAAAvAAAAEAcQ/Y8CBiKi/wEA";

/// 4x4 lossy with an alpha plane: the file `valid-4x4-lossy-alpha.webp` of the image fuzzer.
constexpr std::string_view kLossyWithAlpha =
    "data:image/webp;base64,"
    "UklGRmoAAABXRUJQVlA4WAoAAAAQAAAAAwAAAwAAQUxQSBEAAAAAABEiM0RVZneImaq7zN3u/wBWUDggMgAAANAB"
    "AJ0BKgQABAAAwBIloAJ0ugH4AAOwAP73xF//Rh/DD+GH+MH/9qWftSz9qWf9piAA";

std::optional<std::vector<std::uint8_t>> Load(std::string_view url) {
  NullResourceLoader noResources;
  ImageLoader loader(noResources);
  ImageLoader::Result result = loader.fromUri(url);
  if (const ImageResource* image = std::get_if<ImageResource>(&result)) {
    return image->data;
  }
  return std::nullopt;
}

TEST(WebpFirstDecode, ThreadsThatDecodeTheFirstImagesTogetherAllSucceed) {
  if (!ImageLoader::IsWebpBuiltIn()) {
    GTEST_SKIP() << "This build has no WebP decoder";
  }

  constexpr std::size_t kThreads = 8;
  std::vector<std::optional<std::vector<std::uint8_t>>> lossless(kThreads);
  std::vector<std::optional<std::vector<std::uint8_t>>> lossy(kThreads);
  std::latch start(kThreads);
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < kThreads; ++i) {
    threads.emplace_back([&, i] {
      start.arrive_and_wait();
      lossless[i] = Load(kLossless);
      lossy[i] = Load(kLossyWithAlpha);
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }

  // One color, with alpha rising by 17 per pixel from fully transparent to opaque.
  std::vector<std::uint8_t> expectedLossy;
  for (int alpha = 0; alpha <= 255; alpha += 17) {
    expectedLossy.insert(expectedLossy.end(), {199, 40, 39, static_cast<std::uint8_t>(alpha)});
  }
  EXPECT_THAT(lossless, testing::Each(testing::Optional(testing::ElementsAre(255, 0, 0, 128))));
  EXPECT_THAT(lossy, testing::Each(testing::Optional(testing::ElementsAreArray(expectedLossy))));
}

}  // namespace
}  // namespace donner::svg
