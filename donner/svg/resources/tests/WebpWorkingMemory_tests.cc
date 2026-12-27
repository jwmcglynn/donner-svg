#include "donner/svg/resources/WebpWorkingMemory.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "donner/base/tests/Runfiles.h"
// clang-format off: the new names have to be defined before the library's header.
#include "donner/svg/resources/WebpLibrarySymbols.h"
#include <webp/decode.h>
// clang-format on

namespace donner::svg {
namespace {

using testing::AllOf;
using testing::ElementsAre;
using testing::Field;
using testing::Ge;
using testing::Gt;
using testing::Le;
using testing::NotNull;

constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max();

/// Reads one of the small WebP files the image fuzzer also starts from.
std::vector<std::uint8_t> ReadCorpusFile(const std::string& name) {
  const std::string path =
      Runfiles::instance().Rlocation("donner/svg/resources/tests/image_loader_corpus/" + name);
  std::ifstream stream(path, std::ios::binary);
  EXPECT_TRUE(stream.is_open()) << path;
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

/// One solid color, rgba(16, 32, 48, 128), stored without a palette in 4096x4096 lossless pixels:
/// the most that the default 64 MiB limit on decoded images admits.
std::vector<std::uint8_t> LargestLosslessImage() {
  return {'R',  'I',  'F',  'F',  26,   0,    0,    0,    'W',  'E',  'B',  'P',
          'V',  'P',  '8',  'L',  13,   0,    0,    0,    0x2f, 0xff, 0xcf, 0xff,
          0x13, 0x28, 0x48, 0x21, 0x0a, 0x53, 0xc0, 0x02, 0x00, 0x00};
}

/// What one decode did with its working memory.
struct Usage {
  bool decoded = false;
  bool refused = false;
  std::size_t peakBytes = 0;
  std::size_t leftBytes = 0;
  std::vector<std::uint8_t> firstPixel;
};

/// Matches a decode that ended as given, held a peak that matches \p peakBytes and freed it all.
testing::Matcher<const Usage&> Ended(bool decoded, bool refused,
                                     const testing::Matcher<std::size_t>& peakBytes) {
  return AllOf(
      Field("decoded", &Usage::decoded, decoded), Field("refused", &Usage::refused, refused),
      Field("peakBytes", &Usage::peakBytes, peakBytes), Field("leftBytes", &Usage::leftBytes, 0u));
}

testing::Matcher<const Usage&> Decoded(const testing::Matcher<std::size_t>& peakBytes) {
  return Ended(/*decoded=*/true, /*refused=*/false, peakBytes);
}

testing::Matcher<const Usage&> Refused(const testing::Matcher<std::size_t>& peakBytes) {
  return Ended(/*decoded=*/false, /*refused=*/true, peakBytes);
}

testing::Matcher<const Usage&> Corrupt(const testing::Matcher<std::size_t>& peakBytes) {
  return Ended(/*decoded=*/false, /*refused=*/false, peakBytes);
}

/// Decodes \p file with at most \p limit bytes of working memory.
Usage Decode(const std::vector<std::uint8_t>& file, std::size_t limit) {
  int width = 0;
  int height = 0;
  EXPECT_NE(WebPGetInfo(file.data(), file.size(), &width, &height), 0);
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) *
                                   static_cast<std::size_t>(height) * 4u);

  Usage usage;
  WebpWorkingMemory memory(limit);
  usage.decoded = WebPDecodeRGBAInto(file.data(), file.size(), pixels.data(), pixels.size(),
                                     width * 4) != nullptr;
  usage.refused = memory.refused();
  usage.peakBytes = memory.peakBytes();
  usage.leftBytes = memory.usedBytes();
  usage.firstPixel.assign(pixels.begin(), pixels.begin() + 4);
  return usage;
}

TEST(WebpWorkingMemory, StopsADecodeThatNeedsMoreThanItsDimensionsAllow) {
  const std::size_t limit = WebpWorkingMemory::LimitForDimensions(32, 32);
  EXPECT_THAT(limit, Le(2u * 1024u * 1024u));

  EXPECT_THAT(Decode(ReadCorpusFile("exceeds-working-memory-32x32.webp"), limit),
              Refused(Le(limit)));
}

TEST(WebpWorkingMemory, SameDecodePassesThatLimitWhenUnbounded) {
  EXPECT_THAT(Decode(ReadCorpusFile("exceeds-working-memory-32x32.webp"), kNoLimit),
              Corrupt(Gt(WebpWorkingMemory::LimitForDimensions(32, 32))));
}

TEST(WebpWorkingMemory, AdmitsTheLargestLosslessImage) {
  const Usage usage =
      Decode(LargestLosslessImage(), WebpWorkingMemory::LimitForDimensions(4096, 4096));
  EXPECT_THAT(usage, Decoded(AllOf(Ge(64u * 1024u * 1024u), Le(68u * 1024u * 1024u))));
  EXPECT_THAT(usage.firstPixel, ElementsAre(16, 32, 48, 128));
}

TEST(WebpWorkingMemory, LimitGrowsWithTheDimensionsUpToTheMaximum) {
  // One pixel is one block: 5 + 12 + 256 + 131072 + 20608 bytes.
  EXPECT_EQ(WebpWorkingMemory::LimitForDimensions(1, 1), 151953u);
  // 1024x1024: 5 bytes per pixel, 12 per block, 256 per column, and 2600 code groups.
  EXPECT_EQ(WebpWorkingMemory::LimitForDimensions(1024, 1024), 60003328u);
  EXPECT_EQ(WebpWorkingMemory::LimitForDimensions(4096, 4096), WebpWorkingMemory::kMaximumBytes);
  EXPECT_EQ(WebpWorkingMemory::LimitForDimensions(16384, 16384), WebpWorkingMemory::kMaximumBytes);
}

TEST(WebpWorkingMemory, NothingIsHeldAfterSuccessErrorOrRefusal) {
  for (const std::string name : {"valid-1x1-lossless-alpha.webp", "valid-4x4-lossy-alpha.webp"}) {
    SCOPED_TRACE(name);
    const std::vector<std::uint8_t> file = ReadCorpusFile(name);
    const Usage whole = Decode(file, WebpWorkingMemory::LimitForDimensions(4, 4));
    EXPECT_THAT(whole, Decoded(Ge(1u)));

    // Refuse at every step of the decode: each smaller limit stops one of its allocations.
    for (std::size_t limit = 0; limit < whole.peakBytes; limit += 256) {
      EXPECT_THAT(Decode(file, limit), Refused(Le(limit))) << limit;
    }
  }

  // Rejected while its headers are read, before the first allocation. A decode that fails after
  // allocating is covered by SameDecodePassesThatLimitWhenUnbounded.
  EXPECT_THAT(Decode(ReadCorpusFile("malformed-truncated-lossless.webp"), kNoLimit), Corrupt(0u));
}

TEST(WebpWorkingMemory, CountsOnlyWhileAScopeIsActive) {
  EXPECT_EQ(DonnerWebpMalloc(1), nullptr);
  EXPECT_EQ(DonnerWebpCalloc(1, 1), nullptr);
  DonnerWebpFree(nullptr);

  WebpWorkingMemory memory(kNoLimit);
  EXPECT_EQ(DonnerWebpMalloc(std::numeric_limits<std::size_t>::max()), nullptr);
  EXPECT_EQ(memory.usedBytes(), 0u);
}

TEST(WebpWorkingMemory, AnArrayTooLargeToAddressIsRefused) {
  WebpWorkingMemory memory(kNoLimit);
  EXPECT_FALSE(memory.refused());
  EXPECT_EQ(DonnerWebpCalloc(std::numeric_limits<std::size_t>::max(), 2), nullptr);
  EXPECT_TRUE(memory.refused());
  EXPECT_EQ(memory.usedBytes(), 0u);
}

TEST(WebpWorkingMemory, NestedDecodeHasItsOwnCountAndLimit) {
  WebpWorkingMemory outer(4096);
  void* const outerBlock = DonnerWebpMalloc(1000);
  ASSERT_THAT(outerBlock, NotNull());
  const std::size_t outerBytes = outer.usedBytes();
  EXPECT_THAT(outerBytes, Ge(1000u));

  EXPECT_THAT(Decode(ReadCorpusFile("valid-1x1-lossless-alpha.webp"),
                     WebpWorkingMemory::LimitForDimensions(1, 1)),
              Decoded(Ge(4097u)));

  // The outer count neither saw the nested decode nor lost its limit.
  EXPECT_EQ(outer.usedBytes(), outerBytes);
  EXPECT_FALSE(outer.refused());
  EXPECT_EQ(DonnerWebpMalloc(4096), nullptr);
  EXPECT_TRUE(outer.refused());
  DonnerWebpFree(outerBlock);
  EXPECT_EQ(outer.usedBytes(), 0u);
}

TEST(WebpWorkingMemory, ThreadsCountSeparately) {
  const std::vector<std::uint8_t> small = ReadCorpusFile("valid-4x4-lossy-alpha.webp");
  const std::vector<std::uint8_t> oversized = ReadCorpusFile("exceeds-working-memory-32x32.webp");
  const Usage expected = Decode(small, WebpWorkingMemory::LimitForDimensions(4, 4));
  ASSERT_THAT(expected, Decoded(Ge(1u)));

  WebpWorkingMemory unused(0);
  std::vector<Usage> decoded(4);
  std::vector<Usage> refused(4);
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < 4; ++i) {
    threads.emplace_back([&, i] {
      for (int pass = 0; pass < 50; ++pass) {
        decoded[i] = Decode(small, WebpWorkingMemory::LimitForDimensions(4, 4));
        refused[i] = Decode(oversized, WebpWorkingMemory::LimitForDimensions(32, 32));
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }

  EXPECT_THAT(decoded, testing::Each(Decoded(expected.peakBytes)));
  EXPECT_THAT(refused, testing::Each(Refused(Le(WebpWorkingMemory::LimitForDimensions(32, 32)))));
  EXPECT_EQ(unused.peakBytes(), 0u);
}

}  // namespace
}  // namespace donner::svg
