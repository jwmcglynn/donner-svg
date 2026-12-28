/// @file
/// PNG files with palette indices past the end of their palette. The pixels with such an index must
/// have a fixed value.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/Vector2.h"
#include "donner/base/encoding/tests/PngTestFile.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/RendererImage.h"

namespace donner {
namespace {

using tests::Bytes;
using tests::DecodedPng;
using tests::DecodePng;
using tests::MakeRgbaBitmap;

Bytes Join(std::initializer_list<Bytes> parts) {
  Bytes result;
  for (const Bytes& part : parts) {
    result.insert(result.end(), part.begin(), part.end());
  }
  return result;
}

/// The signature and the header: 4 x 1 pixels with 8-bit palette indices.
const Bytes kStart = {0x89, 'P',  'N',  'G',  0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00,
                      0x0D, 'I',  'H',  'D',  'R',  0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
                      0x00, 0x01, 0x08, 0x03, 0x00, 0x00, 0x00, 0xCE, 0xE2, 0xFF, 0xFF};
/// A palette with one entry, which is green.
const Bytes kPalette = {0x00, 0x00, 0x00, 0x03, 'P',  'L',  'T', 'E',
                        0x00, 0xFF, 0x00, 0x34, 0x5E, 0xC0, 0xA8};
/// Gives the palette entry an alpha of 128.
const Bytes kPaletteAlpha = {0x00, 0x00, 0x00, 0x01, 't',  'R', 'N',
                             'S',  0x80, 0xAD, 0x5E, 0x5B, 0x46};
/// The palette indices 0, 1, 128 and 255.
const Bytes kPixels = {0x00, 0x00, 0x00, 0x10, 'I',  'D',  'A',  'T',  0x78, 0x01,
                       0x01, 0x05, 0x00, 0xFA, 0xFF, 0x00, 0x00, 0x01, 0x80, 0xFF,
                       0x02, 0x07, 0x01, 0x81, 0x4B, 0xF5, 0xE3, 0x5C};
const Bytes kEnd = {0x00, 0x00, 0x00, 0x00, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};

/// Returns \p bitmap with every pixel opaque and its color unchanged.
svg::RendererBitmap WithOpaqueAlpha(svg::RendererBitmap bitmap) {
  for (std::size_t i = 3; i < bitmap.pixels.size(); i += 4) {
    bitmap.pixels[i] = 255;
  }
  return bitmap;
}

struct PngCase {
  std::string_view name;  ///< Refers to a string literal.
  Bytes file;
  std::uint8_t entryAlpha;  ///< The alpha of the only palette entry.

  friend std::ostream& operator<<(std::ostream& os, const PngCase& test) { return os << test.name; }
};

class PngShortPaletteTest : public testing::TestWithParam<PngCase> {};

TEST_P(PngShortPaletteTest, IndicesPastTheEndAreTransparentBlack) {
  const std::string label = "png_short_palette_" + std::string(GetParam().name);
  const DecodedPng actual = DecodePng(GetParam().file);
  ASSERT_THAT(actual.error, testing::Eq(std::nullopt));
  EXPECT_THAT(actual.bitmap.dimensions, testing::Eq(Vector2i(4, 1)));
  editor::tests::CompareBitmapToBitmap(
      actual.bitmap,
      MakeRgbaBitmap(Vector2i(4, 1),
                     {0, 255, 0, GetParam().entryAlpha, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}),
      label, editor::tests::PixelmatchIdentityParams());

  // The comparison above does not see the color of a transparent pixel, so compare the colors
  // without their alpha too.
  editor::tests::CompareBitmapToBitmap(
      WithOpaqueAlpha(actual.bitmap),
      MakeRgbaBitmap(Vector2i(4, 1), {0, 255, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255}),
      label + "_colors", editor::tests::PixelmatchIdentityParams());
}

INSTANTIATE_TEST_SUITE_P(
    Files, PngShortPaletteTest,
    testing::Values(PngCase{"OpaquePalette", Join({kStart, kPalette, kPixels, kEnd}), 255},
                    PngCase{"PaletteAlpha", Join({kStart, kPalette, kPaletteAlpha, kPixels, kEnd}),
                            128}),
    [](const testing::TestParamInfo<PngCase>& info) { return std::string(info.param.name); });

}  // namespace
}  // namespace donner
