#include "donner/base/encoding/PngDecoder.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/base/encoding/tests/PngTestFile.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"

namespace donner {
namespace {

using tests::Bytes;
using tests::DecodedPng;
using tests::DecodePng;
using tests::MakePng;
using tests::MakePngFromChunks;
using tests::MakeRgbaBitmap;
using tests::PngHeaderData;
using tests::PngTestChunk;
using tests::PngTestFormat;
using tests::StoredZlib;

// Color types, as in the header chunk.
constexpr std::uint8_t kGray = 0;
constexpr std::uint8_t kRgb = 2;
constexpr std::uint8_t kPalette = 3;
constexpr std::uint8_t kGrayAlpha = 4;
constexpr std::uint8_t kRgba = 6;

/// Expects that \p file decodes to exactly \p expected.
void ExpectPixels(const Bytes& file, Vector2i size, const Bytes& expected, std::string_view label) {
  const DecodedPng actual = DecodePng(file);
  ASSERT_THAT(actual.error, testing::Eq(std::nullopt)) << label;
  EXPECT_THAT(actual.bitmap.dimensions, testing::Eq(size)) << label;
  editor::tests::CompareBitmapToBitmap(actual.bitmap, MakeRgbaBitmap(size, expected),
                                       "png_decoder_" + std::string(label),
                                       editor::tests::PixelmatchIdentityParams());
  // The bitmap comparison does not see the color of a transparent pixel.
  EXPECT_THAT(actual.bitmap.pixels, testing::ElementsAreArray(expected)) << label;
}

/// Returns opaque pixels with the gray levels \p levels.
Bytes OpaqueGray(const Bytes& levels) {
  Bytes result;
  for (const std::uint8_t level : levels) {
    result.insert(result.end(), {level, level, level, 255});
  }
  return result;
}

/// An image of one row without a filter, and its pixels as worked out by hand.
struct FormatCase {
  std::string_view name;  ///< Refers to a string literal.
  std::uint8_t colorType;
  std::uint8_t bitDepth;
  std::uint32_t width;
  Bytes samples;  ///< Data of the row, without the filter type.
  Bytes expected;
  Bytes palette = {};       ///< Omitted if empty.
  Bytes transparency = {};  ///< Omitted if empty.

  friend std::ostream& operator<<(std::ostream& os, const FormatCase& test) {
    return os << test.name;
  }
};

class PngDecoderFormatTest : public testing::TestWithParam<FormatCase> {};

TEST_P(PngDecoderFormatTest, DecodesToRgba) {
  const FormatCase& test = GetParam();
  std::vector<PngTestChunk> chunks;
  if (!test.palette.empty()) {
    chunks.push_back({"PLTE", test.palette});
  }
  if (!test.transparency.empty()) {
    chunks.push_back({"tRNS", test.transparency});
  }
  Bytes row = {0};
  row.insert(row.end(), test.samples.begin(), test.samples.end());
  chunks.push_back({"IDAT", StoredZlib(row)});
  ExpectPixels(
      MakePng({.width = test.width, .bitDepth = test.bitDepth, .colorType = test.colorType},
              std::move(chunks)),
      Vector2i(static_cast<int>(test.width), 1), test.expected, test.name);
}

std::string FormatCaseName(const testing::TestParamInfo<FormatCase>& info) {
  return std::string(info.param.name);
}

/// Red, green, blue and an arbitrary color.
const Bytes kFourColors = {255, 0, 0, 0, 255, 0, 0, 0, 255, 10, 20, 30};

INSTANTIATE_TEST_SUITE_P(
    ColorTypesAndDepths, PngDecoderFormatTest,
    testing::Values(
        FormatCase{"Gray1",
                   kGray,
                   1,
                   10,
                   {0b10100000, 0b11000000},
                   OpaqueGray({255, 0, 255, 0, 0, 0, 0, 0, 255, 255})},
        FormatCase{
            "Gray2", kGray, 2, 5, {0b00011011, 0b01000000}, OpaqueGray({0, 85, 170, 255, 85})},
        FormatCase{"Gray4", kGray, 4, 3, {0x09, 0xF0}, OpaqueGray({0, 153, 255})},
        FormatCase{"Gray8", kGray, 8, 3, {0, 127, 255}, OpaqueGray({0, 127, 255})},
        FormatCase{"Gray16",
                   kGray,
                   16,
                   3,
                   {0x12, 0xFF, 0x80, 0x00, 0xFF, 0xFF},
                   OpaqueGray({0x12, 0x80, 0xFF})},
        FormatCase{
            "Rgb8", kRgb, 8, 2, {1, 2, 3, 250, 251, 252}, {1, 2, 3, 255, 250, 251, 252, 255}},
        FormatCase{"Rgb16",
                   kRgb,
                   16,
                   2,
                   {1, 255, 2, 254, 3, 253, 250, 0, 251, 1, 252, 2},
                   {1, 2, 3, 255, 250, 251, 252, 255}},
        FormatCase{"Palette1",
                   kPalette,
                   1,
                   3,
                   {0b01100000},
                   {255, 0, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255},
                   kFourColors},
        FormatCase{
            "Palette2",
            kPalette,
            2,
            5,
            {0b00011011, 0b10000000},
            {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 10, 20, 30, 255, 0, 0, 255, 255},
            kFourColors},
        FormatCase{"Palette4",
                   kPalette,
                   4,
                   3,
                   {0x20, 0x30},
                   {0, 0, 255, 255, 255, 0, 0, 255, 10, 20, 30, 255},
                   kFourColors},
        FormatCase{
            "Palette8", kPalette, 8, 2, {3, 1}, {10, 20, 30, 255, 0, 255, 0, 255}, kFourColors},
        FormatCase{
            "GrayAlpha8", kGrayAlpha, 8, 2, {10, 20, 30, 0}, {10, 10, 10, 20, 30, 30, 30, 0}},
        FormatCase{"GrayAlpha16",
                   kGrayAlpha,
                   16,
                   2,
                   {10, 255, 20, 254, 30, 1, 0, 255},
                   {10, 10, 10, 20, 30, 30, 30, 0}},
        FormatCase{
            "Rgba8", kRgba, 8, 2, {1, 2, 3, 4, 250, 251, 252, 0}, {1, 2, 3, 4, 250, 251, 252, 0}},
        FormatCase{"Rgba16",
                   kRgba,
                   16,
                   2,
                   {1, 255, 2, 254, 3, 253, 4, 252, 250, 9, 251, 8, 252, 7, 0, 255},
                   {1, 2, 3, 4, 250, 251, 252, 0}}),
    FormatCaseName);

// The color of a transparent pixel stays as it is in the file.
INSTANTIATE_TEST_SUITE_P(
    Transparency, PngDecoderFormatTest,
    testing::Values(FormatCase{"TransparentGray1",
                               kGray,
                               1,
                               2,
                               {0b10000000},
                               {255, 255, 255, 0, 0, 0, 0, 255},
                               {},
                               {0, 1}},
                    FormatCase{"TransparentGray2",
                               kGray,
                               2,
                               3,
                               {0b01101100},
                               {85, 85, 85, 255, 170, 170, 170, 0, 255, 255, 255, 255},
                               {},
                               {0, 2}},
                    FormatCase{"TransparentGray4",
                               kGray,
                               4,
                               2,
                               {0x9A},
                               {153, 153, 153, 0, 170, 170, 170, 255},
                               {},
                               {0, 9}},
                    FormatCase{"TransparentGray8",
                               kGray,
                               8,
                               2,
                               {127, 128},
                               {127, 127, 127, 0, 128, 128, 128, 255},
                               {},
                               {0, 127}},
                    // Only bits within the bit depth count.
                    FormatCase{"HighBitsOfTheTransparentGray4",
                               kGray,
                               4,
                               2,
                               {0x9A},
                               {153, 153, 153, 0, 170, 170, 170, 255},
                               {},
                               {0xFF, 0xF9}},
                    FormatCase{"HighBitsOfTheTransparentGray8",
                               kGray,
                               8,
                               2,
                               {127, 128},
                               {127, 127, 127, 0, 128, 128, 128, 255},
                               {},
                               {0xFF, 127}},
                    // The two samples differ only in the low byte, which the output does not keep.
                    FormatCase{"TransparentGray16",
                               kGray,
                               16,
                               2,
                               {0x12, 0x34, 0x12, 0x35},
                               {0x12, 0x12, 0x12, 0, 0x12, 0x12, 0x12, 255},
                               {},
                               {0x12, 0x34}},
                    FormatCase{"TransparentRgb8",
                               kRgb,
                               8,
                               4,
                               {1, 2, 3, 0, 2, 3, 1, 0, 3, 1, 2, 0},
                               {1, 2, 3, 0, 0, 2, 3, 255, 1, 0, 3, 255, 1, 2, 0, 255},
                               {},
                               {0, 1, 0, 2, 0, 3}},
                    FormatCase{"TransparentRgb16",
                               kRgb,
                               16,
                               2,
                               {1, 9, 2, 8, 3, 7, 1, 9, 2, 8, 3, 6},
                               {1, 2, 3, 0, 1, 2, 3, 255},
                               {},
                               {1, 9, 2, 8, 3, 7}},
                    // Entries without an alpha are opaque.
                    FormatCase{"TransparentPalette",
                               kPalette,
                               2,
                               4,
                               {0b00011011},
                               {255, 0, 0, 0, 0, 255, 0, 128, 0, 0, 255, 255, 10, 20, 30, 255},
                               kFourColors,
                               {0, 128}}),
    FormatCaseName);

TEST(PngDecoder, ReversesEveryFilter) {
  // Each filtered row was worked out by hand from the pixels below.
  const Bytes rows = {
      0, 10,  20,  30,   //
      1, 15,  10,  236,  //
      2, 5,   251, 245,  //
      3, 90,  0,   45,   //
      4, 246, 10,  66,   //
  };
  const Bytes levels = {
      10,  20, 30,   //
      15,  25, 5,    //
      20,  20, 250,  //
      100, 60, 200,  //
      90,  70, 10,   //
  };
  ExpectPixels(MakePng({.width = 3, .height = 5}, {{"IDAT", StoredZlib(rows)}}), Vector2i(3, 5),
               OpaqueGray(levels), "filters");
}

TEST(PngDecoder, FiltersUseZerosOutsideTheImage) {
  struct Case {
    std::uint8_t filterType;
    std::array<std::uint8_t, 3> secondPixel;
  };
  for (const Case& test : {Case{0, {5, 5, 5}}, Case{1, {15, 25, 35}}, Case{2, {5, 5, 5}},
                           Case{3, {10, 15, 20}}, Case{4, {15, 25, 35}}}) {
    const auto& [red, green, blue] = test.secondPixel;
    ExpectPixels(MakePng({.width = 2, .colorType = kRgb},
                         {{"IDAT", StoredZlib({test.filterType, 10, 20, 30, 5, 5, 5})}}),
                 Vector2i(2, 1), {10, 20, 30, 255, red, green, blue, 255},
                 "first_row_filter_" + std::to_string(int{test.filterType}));
  }
}

TEST(PngDecoder, PaethFilterResolvesTies) {
  struct Case {
    std::string_view name;
    std::uint8_t left;
    std::uint8_t up;
    std::uint8_t upLeft;
    std::uint8_t predictor;
  };
  // The filter estimates left + up - upLeft and takes the closest of the three.
  for (const Case& test :
       {Case{"paeth_upper_left", 10, 20, 15, 15}, Case{"paeth_left_before_upper_left", 2, 5, 4, 2},
        Case{"paeth_up_before_upper_left", 5, 2, 4, 2}}) {
    const auto filteredLeft = static_cast<std::uint8_t>(test.left - test.upLeft);
    const Bytes rows = {0, test.upLeft, test.up, 4, filteredLeft, 0};
    ExpectPixels(MakePng({.width = 2, .height = 2}, {{"IDAT", StoredZlib(rows)}}), Vector2i(2, 2),
                 OpaqueGray({test.upLeft, test.up, test.left, test.predictor}), test.name);
  }
}

TEST(PngDecoder, FiltersRelateWholePixelsButAtLeastOneByte) {
  ExpectPixels(MakePng({.width = 2, .bitDepth = 16, .colorType = kRgba},
                       {{"IDAT", StoredZlib({1, 1, 2, 3, 4, 5, 6, 7, 8, 1, 1, 1, 1, 1, 1, 1, 1})}}),
               Vector2i(2, 1), {1, 3, 5, 7, 2, 4, 6, 8}, "filter_distance_8");
  ExpectPixels(MakePng({.width = 4, .bitDepth = 4}, {{"IDAT", StoredZlib({1, 0x12, 0x11})}}),
               Vector2i(4, 1), OpaqueGray({0x11, 0x22, 0x22, 0x33}), "filter_distance_below_1");
}

/// The pass that stores each pixel of an 8 x 8 tile, from the PNG specification.
constexpr std::array<std::string_view, 8> kAdam7Tile = {
    "16462646",  //
    "77777777",  //
    "56565656",  //
    "77777777",  //
    "36463646",  //
    "77777777",  //
    "56565656",  //
    "77777777",
};

/// Packs samples of \p bitDepth bits, at most 8, into bytes.
Bytes PackSamples(const Bytes& samples, int bitDepth) {
  Bytes result;
  int freeBits = 0;
  for (const std::uint8_t sample : samples) {
    if (freeBits == 0) {
      result.push_back(0);
      freeBits = 8;
    }
    freeBits -= bitDepth;
    result.back() |= static_cast<std::uint8_t>(sample << freeBits);
  }
  return result;
}

/// Returns the rows of all passes over an interlaced gray image. \p samples holds one per byte.
Bytes InterlacedRows(const Bytes& samples, int width, int height, int bitDepth) {
  Bytes result;
  for (char pass = '1'; pass <= '7'; ++pass) {
    bool isFirstRow = true;
    for (int y = 0; y < height; ++y) {
      Bytes row;
      for (int x = 0; x < width; ++x) {
        if (kAdam7Tile[static_cast<std::size_t>(y % 8)][static_cast<std::size_t>(x % 8)] == pass) {
          row.push_back(samples[static_cast<std::size_t>(y * width + x)]);
        }
      }
      if (row.empty()) {
        continue;
      }
      // In the first row of a pass, the filter that adds the row above changes nothing.
      result.push_back(isFirstRow ? 2 : 0);
      isFirstRow = false;
      const Bytes packed = PackSamples(row, bitDepth);
      result.insert(result.end(), packed.begin(), packed.end());
    }
  }
  return result;
}

class PngDecoderInterlaceTest : public testing::TestWithParam<int> {};

TEST_P(PngDecoderInterlaceTest, DecodesEverySizeUpToNine) {
  // The smaller sizes leave some passes without pixels, and 9 goes past the first tile.
  const int bitDepth = GetParam();
  for (int height = 1; height <= 9; ++height) {
    for (int width = 1; width <= 9; ++width) {
      Bytes samples;
      Bytes levels;
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          const int value = bitDepth == 8 ? y * 16 + x + 1 : (x * 3 + y * 5) % 7 % 2;
          samples.push_back(static_cast<std::uint8_t>(value));
          levels.push_back(static_cast<std::uint8_t>(bitDepth == 8 ? value : value * 255));
        }
      }
      const Bytes rows = InterlacedRows(samples, width, height, bitDepth);
      ExpectPixels(MakePng({.width = static_cast<std::uint32_t>(width),
                            .height = static_cast<std::uint32_t>(height),
                            .bitDepth = static_cast<std::uint8_t>(bitDepth),
                            .interlaced = true},
                           {{"IDAT", StoredZlib(rows)}}),
                   Vector2i(width, height), OpaqueGray(levels),
                   "adam7_gray" + std::to_string(bitDepth) + "_" + std::to_string(width) + "x" +
                       std::to_string(height));
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Depths, PngDecoderInterlaceTest, testing::Values(1, 8),
                         testing::PrintToStringParamName());

TEST(PngDecoder, ReadsPixelDataAcrossChunks) {
  const Bytes compressed = StoredZlib({0, 1, 2, 3, 0, 4, 5, 6});
  std::vector<PngTestChunk> chunks = {{"IDAT", {}}};
  for (const std::uint8_t byte : compressed) {
    chunks.push_back({"IDAT", {byte}});
    chunks.push_back({"IDAT", {}});
    chunks.push_back({"tEXt", {'a', 0, 'b'}});
  }
  ExpectPixels(MakePng({.width = 3, .height = 2}, std::move(chunks)), Vector2i(3, 2),
               OpaqueGray({1, 2, 3, 4, 5, 6}), "split_image_data");
}

TEST(PngDecoder, ARunContinuesAfterTheEndOfTheInput) {
  // DEFLATE data for 220 zero bytes, cut off right after the run that covers all but the first.
  // The first row already uses all of the input.
  ExpectPixels(
      MakePng({.width = 10, .height = 20}, {{"IDAT", {0x78, 0xDA, 0x63, 0x60, 0x18, 0xBE, 0x00}}}),
      Vector2i(10, 20), OpaqueGray(Bytes(200, 0)), "run_after_input");
}

TEST(PngDecoder, IgnoresUnknownAncillaryChunksAndDataAfterTheEnd) {
  Bytes file = MakePng(
      {},
      {{"gAMA", {0, 0, 0, 1}}, {"tEXt", {}}, {"IDAT", StoredZlib({0, 77})}, {"abCD", {1, 2, 3}}});
  file.insert(file.end(), {1, 2, 3, 4, 'I', 'H', 'D', 'R', 5, 6, 7, 8});
  ExpectPixels(file, Vector2i(1, 1), OpaqueGray({77}), "unknown_ancillary_chunks");
}

TEST(PngDecoder, ImageWithoutAPaletteMayStillContainOne) {
  ExpectPixels(
      MakePng({.colorType = kRgb}, {{"PLTE", kFourColors}, {"IDAT", StoredZlib({0, 7, 8, 9})}}),
      Vector2i(1, 1), {7, 8, 9, 255}, "suggested_palette");
}

TEST(PngDecoder, IgnoresAPaletteThatItDoesNotNeed) {
  for (const Bytes& palette : {Bytes{}, Bytes{1, 2, 3, 4}, Bytes(257u * 3u, 0)}) {
    SCOPED_TRACE(palette.size());
    ExpectPixels(MakePng({}, {{"PLTE", palette}, {"IDAT", StoredZlib({0, 77})}}), Vector2i(1, 1),
                 OpaqueGray({77}), "unused_palette_before_image_data");
    ExpectPixels(MakePng({}, {{"IDAT", StoredZlib({0, 77})}, {"PLTE", palette}}), Vector2i(1, 1),
                 OpaqueGray({77}), "unused_palette_after_image_data");
  }
}

/// A transparency chunk that has no effect.
struct IgnoredTransparencyCase {
  std::string_view name;  ///< Refers to a string literal.
  Bytes file;
  Bytes pixel;  ///< Expected color of the only pixel.

  friend std::ostream& operator<<(std::ostream& os, const IgnoredTransparencyCase& test) {
    return os << test.name;
  }
};

class PngDecoderIgnoredTransparencyTest : public testing::TestWithParam<IgnoredTransparencyCase> {};

TEST_P(PngDecoderIgnoredTransparencyTest, ShowsTheImageWithoutIt) {
  ExpectPixels(GetParam().file, Vector2i(1, 1), GetParam().pixel,
               "ignored_transparency_" + std::string(GetParam().name));
}

// Every image has one pixel, whose samples are 0 or, with several channels, count up from 1.
INSTANTIATE_TEST_SUITE_P(
    Transparency, PngDecoderIgnoredTransparencyTest,
    testing::Values(
        IgnoredTransparencyCase{
            "BeforeThePalette",
            MakePng({.colorType = kPalette},
                    {{"tRNS", {0}}, {"PLTE", {1, 2, 3}}, {"IDAT", StoredZlib({0, 0})}}),
            {1, 2, 3, 255}},
        IgnoredTransparencyCase{
            "LongerThanThePalette",
            MakePng({.colorType = kPalette},
                    {{"PLTE", {1, 2, 3}}, {"tRNS", {0, 0}}, {"IDAT", StoredZlib({0, 0})}}),
            {1, 2, 3, 255}},
        IgnoredTransparencyCase{"SecondForAPalette",
                                MakePng({.colorType = kPalette}, {{"PLTE", {1, 2, 3}},
                                                                  {"tRNS", {40}},
                                                                  {"tRNS", {0}},
                                                                  {"IDAT", StoredZlib({0, 0})}}),
                                {1, 2, 3, 40}},
        IgnoredTransparencyCase{
            "SecondForGray",
            MakePng({}, {{"tRNS", {0, 9}}, {"tRNS", {0, 0}}, {"IDAT", StoredZlib({0, 0})}}),
            {0, 0, 0, 255}},
        IgnoredTransparencyCase{"AfterThePixelData",
                                MakePng({}, {{"IDAT", StoredZlib({0, 0})}, {"tRNS", {0, 0}}}),
                                {0, 0, 0, 255}},
        IgnoredTransparencyCase{
            "AfterThePixelDataOfAPalette",
            MakePng({.colorType = kPalette},
                    {{"PLTE", {1, 2, 3}}, {"IDAT", StoredZlib({0, 0})}, {"tRNS", {0}}}),
            {1, 2, 3, 255}},
        IgnoredTransparencyCase{"TooShortForGray",
                                MakePng({}, {{"tRNS", {0}}, {"IDAT", StoredZlib({0, 0})}}),
                                {0, 0, 0, 255}},
        IgnoredTransparencyCase{
            "TooShortForRgb",
            MakePng({.colorType = kRgb}, {{"tRNS", {0, 1}}, {"IDAT", StoredZlib({0, 1, 2, 3})}}),
            {1, 2, 3, 255}},
        IgnoredTransparencyCase{"ForGrayAlpha",
                                MakePng({.colorType = kGrayAlpha},
                                        {{"tRNS", {0, 1, 0, 2}}, {"IDAT", StoredZlib({0, 1, 2})}}),
                                {1, 1, 1, 2}},
        IgnoredTransparencyCase{
            "ForRgba",
            MakePng({.colorType = kRgba},
                    {{"tRNS", {0, 1, 0, 2, 0, 3}}, {"IDAT", StoredZlib({0, 1, 2, 3, 4})}}),
            {1, 2, 3, 4}}),
    [](const testing::TestParamInfo<IgnoredTransparencyCase>& info) {
      return std::string(info.param.name);
    });

TEST(PngDecoder, WorkingMemoryIsTwoRowsAndTheStateOfZlib) {
  constexpr std::uint32_t kWidth = 4096;
  constexpr std::uint32_t kHeight = 256;
  constexpr std::size_t kTwoRows = 2u * (1u + kWidth);
  // The state includes the last 32 KiB of output.
  constexpr std::size_t kMaxZlibState = 65536;
  const Bytes rows(std::size_t{1u + kWidth} * kHeight, 0);
  ASSERT_THAT(rows.size(), testing::Gt(4u * (kTwoRows + kMaxZlibState)));

  for (const bool interlaced : {false, true}) {
    // Interlacing adds 224 rows, and so filter types. Without it, the added bytes are extra data.
    Bytes data = rows;
    data.resize(rows.size() + kHeight);
    const DecodedPng decoded =
        DecodePng(MakePng({.width = kWidth, .height = kHeight, .interlaced = interlaced},
                          {{"IDAT", StoredZlib(data)}}));
    EXPECT_THAT(decoded.error, testing::Eq(std::nullopt)) << "interlaced: " << interlaced;
    EXPECT_THAT(decoded.workingBytes,
                testing::AllOf(testing::Gt(kTwoRows), testing::Le(kTwoRows + kMaxZlibState)))
        << "interlaced: " << interlaced;
  }
}

TEST(PngDecoder, AcceptsOnlyTheFormatsOfTheSpecification) {
  const auto isValid = [](int colorType, int bitDepth) {
    const bool isWholeBytes = bitDepth == 8 || bitDepth == 16;
    const bool isPacked = bitDepth == 1 || bitDepth == 2 || bitDepth == 4;
    switch (colorType) {
      case kGray: return isPacked || isWholeBytes;
      case kPalette: return isPacked || bitDepth == 8;
      case kRgb:
      case kGrayAlpha:
      case kRgba: return isWholeBytes;
      default: return false;
    }
  };
  using SizeOrError = std::variant<PngDecoder::Size, PngDecoder::Error>;
  for (int colorType = 0; colorType <= 8; ++colorType) {
    for (int bitDepth = 0; bitDepth <= 32; ++bitDepth) {
      const SizeOrError expected = isValid(colorType, bitDepth)
                                       ? SizeOrError(PngDecoder::Size{.width = 1, .height = 1})
                                       : SizeOrError(PngDecoder::Error::InvalidHeader);
      EXPECT_THAT(PngDecoder::ReadSize(MakePng({.bitDepth = static_cast<std::uint8_t>(bitDepth),
                                                .colorType = static_cast<std::uint8_t>(colorType)},
                                               {{"PLTE", kFourColors}})),
                  testing::Eq(expected))
          << "color type " << colorType << ", bit depth " << bitDepth;
    }
  }
}

/// A file that does not decode.
struct ErrorCase {
  std::string_view name;  ///< Refers to a string literal.
  Bytes file;
  PngDecoder::Error error;
  bool hasSize = false;  ///< Whether the size can still be read.

  friend std::ostream& operator<<(std::ostream& os, const ErrorCase& test) {
    return os << test.name;
  }
};

class PngDecoderErrorTest : public testing::TestWithParam<ErrorCase> {};

TEST_P(PngDecoderErrorTest, Rejects) {
  const ErrorCase& test = GetParam();
  if (test.hasSize) {
    EXPECT_THAT(PngDecoder::ReadSize(test.file),
                testing::VariantWith<PngDecoder::Size>(testing::_));
  } else {
    EXPECT_THAT(PngDecoder::ReadSize(test.file),
                testing::VariantWith<PngDecoder::Error>(test.error));
  }
  Bytes pixels(4);
  EXPECT_THAT(PngDecoder::Decode(test.file, pixels), testing::Optional(test.error));
}

/// Pixel data for one gray pixel of 8 bits.
const Bytes kOnePixel = StoredZlib({0, 77});

Bytes WithoutLastBytes(Bytes bytes, std::size_t count) {
  bytes.resize(bytes.size() - count);
  return bytes;
}

/// Returns a file whose header chunk holds \p header.
Bytes PngWithHeader(const Bytes& header) {
  return MakePngFromChunks({{"IHDR", header}, {"IDAT", kOnePixel}, {"IEND", {}}});
}

/// Returns the header of an image with one gray pixel, with \p value at \p index.
Bytes HeaderWithByte(std::size_t index, std::uint8_t value) {
  Bytes header = PngHeaderData({});
  header[index] = value;
  return header;
}

/// Returns a file with a chunk that claims to hold \p length bytes but holds only four.
Bytes PngWithChunkLength(std::uint32_t length) {
  Bytes file = MakePngFromChunks({{"IHDR", PngHeaderData({})}, {"IDAT", kOnePixel}});
  tests::AppendUint32(file, length);
  file.insert(file.end(), {'t', 'E', 'X', 't', 1, 2, 3, 4, 0, 0, 0, 0});
  return file;
}

std::string ErrorCaseName(const testing::TestParamInfo<ErrorCase>& info) {
  return std::string(info.param.name);
}

INSTANTIATE_TEST_SUITE_P(
    Chunks, PngDecoderErrorTest,
    testing::Values(
        ErrorCase{"Empty", {}, PngDecoder::Error::NotPng},
        ErrorCase{"PartOfTheSignature", {0x89, 'P', 'N', 'G'}, PngDecoder::Error::NotPng},
        ErrorCase{"WrongSignature",
                  {0x89, 'P', 'N', 'G', 0x0A, 0x0D, 0x1A, 0x0A},
                  PngDecoder::Error::NotPng},
        ErrorCase{"OnlyTheSignature", MakePngFromChunks({}), PngDecoder::Error::InvalidChunk},
        ErrorCase{
            "HeaderIsNotFirst",
            MakePngFromChunks(
                {{"tEXt", {}}, {"IHDR", PngHeaderData({})}, {"IDAT", kOnePixel}, {"IEND", {}}}),
            PngDecoder::Error::InvalidChunk},
        ErrorCase{"AppleChunkBeforeTheHeader",
                  MakePngFromChunks({{"CgBI", {0x50, 0, 0x20, 2}},
                                     {"IHDR", PngHeaderData({})},
                                     {"IDAT", kOnePixel},
                                     {"IEND", {}}}),
                  PngDecoder::Error::InvalidChunk},
        ErrorCase{"SecondHeader", MakePng({}, {{"IHDR", PngHeaderData({})}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidChunk},
        ErrorCase{"NoPixelData", MakePng({}, {}), PngDecoder::Error::InvalidChunk, true},
        ErrorCase{"EndsBeforeThePixelData", MakePngFromChunks({{"IHDR", PngHeaderData({})}}),
                  PngDecoder::Error::InvalidChunk},
        ErrorCase{"NoEnd", MakePngFromChunks({{"IHDR", PngHeaderData({})}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidChunk, true},
        ErrorCase{"EndWithoutAChecksum", WithoutLastBytes(MakePng({}, {{"IDAT", kOnePixel}}), 4),
                  PngDecoder::Error::InvalidChunk},
        ErrorCase{"ChunkOneByteTooLong", PngWithChunkLength(5), PngDecoder::Error::InvalidChunk},
        ErrorCase{"ChunkOfTheLargestLength", PngWithChunkLength(0x7FFFFFFF),
                  PngDecoder::Error::InvalidChunk},
        ErrorCase{"ChunkWhoseEndOverflows", PngWithChunkLength(0xFFFFFFFC),
                  PngDecoder::Error::InvalidChunk},
        ErrorCase{"UnknownCriticalChunk", MakePng({}, {{"ABCD", {}}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::UnknownCriticalChunk},
        ErrorCase{"UnknownCriticalChunkAfterThePixelData",
                  MakePng({}, {{"IDAT", kOnePixel}, {"ABCD", {}}}),
                  PngDecoder::Error::UnknownCriticalChunk, true}),
    ErrorCaseName);

INSTANTIATE_TEST_SUITE_P(
    Header, PngDecoderErrorTest,
    testing::Values(
        ErrorCase{"HeaderTooShort", PngWithHeader(WithoutLastBytes(PngHeaderData({}), 1)),
                  PngDecoder::Error::InvalidHeader},
        ErrorCase{"HeaderTooLong", PngWithHeader({0, 0, 0, 1, 0, 0, 0, 1, 8, 0, 0, 0, 0, 0}),
                  PngDecoder::Error::InvalidHeader},
        ErrorCase{"ZeroWidth", PngWithHeader(HeaderWithByte(3, 0)),
                  PngDecoder::Error::InvalidHeader},
        ErrorCase{"ZeroHeight", PngWithHeader(HeaderWithByte(7, 0)),
                  PngDecoder::Error::InvalidHeader},
        // Both are one more than the largest dimension, because the last byte stays 1.
        ErrorCase{"TooWide", PngWithHeader(HeaderWithByte(0, 1)), PngDecoder::Error::InvalidHeader},
        ErrorCase{"TooHigh", PngWithHeader(HeaderWithByte(4, 1)), PngDecoder::Error::InvalidHeader},
        ErrorCase{"UnknownCompression", PngWithHeader(HeaderWithByte(10, 1)),
                  PngDecoder::Error::InvalidHeader},
        ErrorCase{"UnknownFilterMethod", PngWithHeader(HeaderWithByte(11, 1)),
                  PngDecoder::Error::InvalidHeader},
        ErrorCase{"UnknownInterlacing", PngWithHeader(HeaderWithByte(12, 2)),
                  PngDecoder::Error::InvalidHeader}),
    ErrorCaseName);

INSTANTIATE_TEST_SUITE_P(
    Palette, PngDecoderErrorTest,
    testing::Values(
        ErrorCase{"NoPalette", MakePng({.colorType = kPalette}, {{"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidPalette},
        ErrorCase{"EmptyPalette",
                  MakePng({.colorType = kPalette}, {{"PLTE", {}}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidPalette},
        ErrorCase{"PartOfAPaletteEntry",
                  MakePng({.colorType = kPalette}, {{"PLTE", {1, 2, 3, 4}}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidPalette},
        ErrorCase{
            "PaletteWith257Entries",
            MakePng({.colorType = kPalette}, {{"PLTE", Bytes(257u * 3u, 0)}, {"IDAT", kOnePixel}}),
            PngDecoder::Error::InvalidPalette},
        ErrorCase{"PaletteAfterThePixelData",
                  MakePng({.colorType = kPalette}, {{"IDAT", kOnePixel}, {"PLTE", kFourColors}}),
                  PngDecoder::Error::InvalidPalette},
        ErrorCase{"SecondPalette",
                  MakePng({.colorType = kPalette},
                          {{"PLTE", kFourColors}, {"PLTE", kFourColors}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidPalette},
        ErrorCase{"SecondPaletteAfterThePixelData",
                  MakePng({.colorType = kPalette},
                          {{"PLTE", kFourColors}, {"IDAT", kOnePixel}, {"PLTE", {1, 2, 3}}}),
                  PngDecoder::Error::InvalidPalette, true},
        ErrorCase{"SecondUnusedPalette",
                  MakePng({}, {{"PLTE", kFourColors}, {"PLTE", {}}, {"IDAT", kOnePixel}}),
                  PngDecoder::Error::InvalidPalette}),
    ErrorCaseName);

INSTANTIATE_TEST_SUITE_P(
    PixelData, PngDecoderErrorTest,
    testing::Values(ErrorCase{"OnlyEmptyChunks", MakePng({}, {{"IDAT", {}}, {"IDAT", {}}}),
                              PngDecoder::Error::InvalidImageData, true},
                    ErrorCase{"MissingByte", MakePng({}, {{"IDAT", StoredZlib({0})}}),
                              PngDecoder::Error::InvalidImageData, true},
                    ErrorCase{"TruncatedInput",
                              MakePng({}, {{"IDAT", WithoutLastBytes(kOnePixel, 5)}}),
                              PngDecoder::Error::InvalidImageData, true},
                    ErrorCase{"NotZlib", MakePng({}, {{"IDAT", {1, 2, 3, 4, 5, 6, 7, 8, 9}}}),
                              PngDecoder::Error::InvalidImageData, true},
                    ErrorCase{"UnknownFilterType", MakePng({}, {{"IDAT", StoredZlib({5, 77})}}),
                              PngDecoder::Error::InvalidImageData, true}),
    ErrorCaseName);

TEST(PngDecoder, OutputMustHaveTheSizeOfTheImage) {
  const Bytes file =
      MakePng({.width = 3, .height = 2}, {{"IDAT", StoredZlib({0, 1, 2, 3, 0, 4, 5, 6})}});
  EXPECT_THAT(PngDecoder::ReadSize(file),
              testing::VariantWith<PngDecoder::Size>(PngDecoder::Size{.width = 3, .height = 2}));
  for (const std::size_t size : {0u, 23u, 25u}) {
    Bytes pixels(size, 99);
    EXPECT_THAT(PngDecoder::Decode(file, pixels),
                testing::Optional(PngDecoder::Error::OutputSizeMismatch))
        << size;
    EXPECT_THAT(pixels, testing::Each(99)) << size;
  }
  Bytes pixels(24);
  EXPECT_THAT(PngDecoder::Decode(file, pixels), testing::Eq(std::nullopt));
}

}  // namespace
}  // namespace donner
