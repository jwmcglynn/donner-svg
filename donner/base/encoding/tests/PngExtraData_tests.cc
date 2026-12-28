/// @file
/// PNG files whose compressed data holds more bytes than the image needs. The image still decodes,
/// and the memory for it depends on its dimensions and format, not on the extra bytes.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/base/encoding/PngDecoder.h"
#include "donner/base/encoding/tests/PngTestFile.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"

namespace donner {
namespace {

using tests::AppendUint32;
using tests::Bytes;
using tests::DecodedPng;
using tests::DecodePng;

/// Writes DEFLATE data, whose bits start at the least significant bit of each byte.
class DeflateWriter {
public:
  /// Adds a block that holds \p data without compression, at most 65535 bytes.
  void storedBlock(const Bytes& data, bool last) {
    bits(last ? 1 : 0, 3);
    while (bitCount_ != 0) {
      bits(0, 1);
    }
    const auto size = static_cast<std::uint32_t>(data.size());
    bits(size, 16);
    bits(size ^ 0xFFFFu, 16);
    bytes_.insert(bytes_.end(), data.begin(), data.end());
  }

  /// Adds a last block that repeats the previous byte \p runs times 258 times.
  void repeatedByteBlock(int runs) {
    bits(1, 1);  // The last block.
    bits(1, 2);  // Fixed Huffman codes.
    for (int i = 0; i < runs; ++i) {
      huffmanCode(0b11000101, 8);  // Length 258.
      huffmanCode(0, 5);           // Distance 1.
    }
    huffmanCode(0, 7);  // The end of the block.
  }

  /// Adds a block of the reserved type, which is an error.
  void invalidBlock() {
    bits(1, 1);  // The last block.
    bits(3, 2);  // The reserved type.
  }

  Bytes finish() {
    while (bitCount_ != 0) {
      bits(0, 1);
    }
    return std::move(bytes_);
  }

private:
  void bits(std::uint32_t value, int count) {
    for (int i = 0; i < count; ++i) {
      if (bitCount_ == 0) {
        bytes_.push_back(0);
      }
      bytes_.back() |= static_cast<std::uint8_t>(((value >> i) & 1u) << bitCount_);
      bitCount_ = (bitCount_ + 1) % 8;
    }
  }

  void huffmanCode(std::uint32_t code, int count) {
    for (int i = count - 1; i >= 0; --i) {
      bits(code >> i, 1);
    }
  }

  Bytes bytes_;
  int bitCount_ = 0;
};

struct ImageFormat {
  std::string_view name;  ///< Refers to a string literal.
  Vector2i size;
  std::uint8_t bitDepth;
  std::uint8_t colorType;
  bool interlaced;
  std::size_t dataSize;  ///< Bytes of all rows, each with its filter type.

  friend std::ostream& operator<<(std::ostream& os, const ImageFormat& format) {
    return os << format.name;
  }
};

Bytes MakeFile(const ImageFormat& format, const Bytes& deflateData) {
  std::vector<tests::PngTestChunk> chunks;
  if (format.colorType == 3) {
    chunks.push_back({"PLTE", {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255}});
  }
  Bytes compressed = {0x78, 0x01};
  compressed.insert(compressed.end(), deflateData.begin(), deflateData.end());
  AppendUint32(compressed, 0);
  chunks.push_back({"IDAT", std::move(compressed)});
  return tests::MakePng({.width = static_cast<std::uint32_t>(format.size.x),
                         .height = static_cast<std::uint32_t>(format.size.y),
                         .bitDepth = format.bitDepth,
                         .colorType = format.colorType,
                         .interlaced = format.interlaced},
                        std::move(chunks));
}

/// Row data for \p format. Every value is a valid filter type, and the last four, or all of fewer,
/// are equal.
Bytes RowData(const ImageFormat& format) {
  Bytes result(format.dataSize, 1);
  for (std::size_t i = 0; i + 4 < result.size(); ++i) {
    result[i] = static_cast<std::uint8_t>(i % 5);
  }
  return result;
}

/// \ref RowData without its last three bytes, but at least one byte.
Bytes RowDataStart(const ImageFormat& format) {
  Bytes result = RowData(format);
  result.resize(std::max<std::size_t>(result.size(), 4) - 3);
  return result;
}

/// More than two rows of these small images and the state of zlib, which includes the last 32 KiB
/// of its output, but far less than the extra bytes.
constexpr std::size_t kMaxWorkingBytes = 65536;

class PngExtraDataTest : public testing::TestWithParam<ImageFormat> {
protected:
  /// Expects that \p deflateData, which holds more than the row data, gives the same image as the
  /// row data alone, and that decoding allocates no memory for the extra bytes.
  void expectSameImageInBoundedMemory(const Bytes& deflateData, std::string_view label) {
    DeflateWriter exactWriter;
    exactWriter.storedBlock(RowData(GetParam()), /*last=*/true);
    const DecodedPng exact = DecodePng(MakeFile(GetParam(), exactWriter.finish()));
    ASSERT_THAT(exact.error, testing::Eq(std::nullopt));

    const DecodedPng actual = DecodePng(MakeFile(GetParam(), deflateData));
    ASSERT_THAT(actual.error, testing::Eq(std::nullopt));
    EXPECT_THAT(actual.workingBytes,
                testing::AllOf(testing::Gt(0u), testing::Le(kMaxWorkingBytes)));
    EXPECT_THAT(actual.bitmap.dimensions, testing::Eq(GetParam().size));
    editor::tests::CompareBitmapToBitmap(
        actual.bitmap, exact.bitmap,
        "png_extra_data_" + std::string(GetParam().name) + "_" + std::string(label),
        editor::tests::PixelmatchIdentityParams());
  }
};

/// Number of 258-byte runs after the row data.
constexpr int kExtraRuns = 4096;

TEST_P(PngExtraDataTest, AfterTheLastRow) {
  DeflateWriter writer;
  writer.storedBlock(RowData(GetParam()), /*last=*/false);
  writer.repeatedByteBlock(kExtraRuns);
  expectSameImageInBoundedMemory(writer.finish(), "after");
}

TEST_P(PngExtraDataTest, InARunThatStartsInTheLastRow) {
  DeflateWriter writer;
  writer.storedBlock(RowDataStart(GetParam()), /*last=*/false);
  writer.repeatedByteBlock(kExtraRuns);
  expectSameImageInBoundedMemory(writer.finish(), "run");
}

TEST_P(PngExtraDataTest, InABlockThatStartsInTheLastRow) {
  DeflateWriter writer;
  writer.storedBlock(RowDataStart(GetParam()), /*last=*/false);
  writer.storedBlock(Bytes(1000, RowData(GetParam()).back()), /*last=*/false);
  writer.repeatedByteBlock(kExtraRuns);
  expectSameImageInBoundedMemory(writer.finish(), "block");
}

// Fails if the decoder makes room for even one byte more than the rows need.
TEST_P(PngExtraDataTest, AnErrorAfterTheFirstExtraByteIsIgnored) {
  DeflateWriter writer;
  writer.storedBlock(RowData(GetParam()), /*last=*/false);
  writer.storedBlock({0}, /*last=*/false);
  writer.invalidBlock();
  expectSameImageInBoundedMemory(writer.finish(), "error");
}

TEST_P(PngExtraDataTest, OneMissingByteIsAnError) {
  Bytes data = RowData(GetParam());
  data.pop_back();
  DeflateWriter writer;
  writer.storedBlock(data, /*last=*/true);
  EXPECT_THAT(DecodePng(MakeFile(GetParam(), writer.finish())).error,
              testing::Optional(PngDecoder::Error::InvalidImageData));
}

// The sizes are the sum over the rows, and for interlaced images over the rows of each pass, of one
// byte for the filter type and the pixels of the row rounded up to whole bytes. A pass without
// pixels has no rows: in the 1x1 image only the first pass has any.
INSTANTIATE_TEST_SUITE_P(Formats, PngExtraDataTest,
                         testing::Values(ImageFormat{"Gray8", {5, 5}, 8, 0, false, 30},
                                         ImageFormat{"Gray1", {9, 4}, 1, 0, false, 12},
                                         ImageFormat{"Rgb8", {3, 4}, 8, 2, false, 40},
                                         ImageFormat{"Rgba16", {3, 4}, 16, 6, false, 100},
                                         ImageFormat{"Palette2", {5, 5}, 2, 3, false, 15},
                                         ImageFormat{"InterlacedGray1", {9, 9}, 1, 0, true, 42},
                                         ImageFormat{"InterlacedRgba16", {5, 5}, 16, 6, true, 211},
                                         ImageFormat{"InterlacedPalette8", {5, 5}, 8, 3, true, 36},
                                         ImageFormat{"InterlacedOnePixel", {1, 1}, 8, 0, true, 2}),
                         [](const testing::TestParamInfo<ImageFormat>& info) {
                           return std::string(info.param.name);
                         });

}  // namespace
}  // namespace donner
