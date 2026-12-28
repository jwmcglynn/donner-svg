/// @file
/// PNG files whose compressed data holds more bytes than the image needs. The image still decodes,
/// and the memory for it depends on its dimensions and format, not on the extra bytes.
///
/// This file compiles the decoder a second time, with an allocator that records the largest
/// request. The decoder itself is the one that Donner uses.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/RendererImage.h"

namespace donner::svg {
namespace {

std::size_t gLargestRequest = 0;

void* AllocateRecorded(std::size_t size) {
  gLargestRequest = std::max(gLargestRequest, size);
  return std::malloc(size);
}

void* ReallocateRecorded(void* memory, std::size_t size) {
  gLargestRequest = std::max(gLargestRequest, size);
  return std::realloc(memory, size);
}

}  // namespace
}  // namespace donner::svg

// The same decoders as in third_party/BUILD.stb.
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_MALLOC(size) donner::svg::AllocateRecorded(size)
#define STBI_REALLOC(memory, size) donner::svg::ReallocateRecorded(memory, size)
#define STBI_FREE(memory) std::free(memory)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wself-assign"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb/stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace donner::svg {
namespace {

using Bytes = std::vector<std::uint8_t>;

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

void AppendUint32(Bytes& bytes, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<std::uint8_t>(value >> shift));
  }
}

/// Adds a chunk with a checksum of 0, which the decoder does not verify.
void AppendChunk(Bytes& file, std::string_view type, const Bytes& data) {
  AppendUint32(file, static_cast<std::uint32_t>(data.size()));
  file.insert(file.end(), type.begin(), type.end());
  file.insert(file.end(), data.begin(), data.end());
  AppendUint32(file, 0);
}

Bytes MakePng(const ImageFormat& format, const Bytes& deflateData) {
  Bytes header;
  AppendUint32(header, static_cast<std::uint32_t>(format.size.x));
  AppendUint32(header, static_cast<std::uint32_t>(format.size.y));
  header.insert(header.end(), {format.bitDepth, format.colorType, 0, 0,
                               static_cast<std::uint8_t>(format.interlaced ? 1 : 0)});

  Bytes file = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  AppendChunk(file, "IHDR", header);
  if (format.colorType == 3) {
    AppendChunk(file, "PLTE", {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255});
  }
  Bytes compressed = {0x78, 0x01};
  compressed.insert(compressed.end(), deflateData.begin(), deflateData.end());
  AppendUint32(compressed, 0);
  AppendChunk(file, "IDAT", compressed);
  AppendChunk(file, "IEND", {});
  return file;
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

struct Decoded {
  std::optional<RendererBitmap> bitmap;
  std::size_t largestRequest = 0;
};

/// Decodes to RGBA like ImageLoader.
Decoded Decode(const Bytes& file) {
  gLargestRequest = 0;
  int width = 0;
  int height = 0;
  int channels = 0;
  stbi_uc* data = stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &width, &height,
                                        &channels, 4);
  Decoded result{.largestRequest = gLargestRequest};
  if (data != nullptr) {
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4u;
    result.bitmap = RendererBitmap{.dimensions = Vector2i(width, height),
                                   .pixels = Bytes(data, data + rowBytes * height),
                                   .rowBytes = rowBytes,
                                   .alphaType = AlphaType::Unpremultiplied};
    stbi_image_free(data);
  }
  return result;
}

class PngExtraDataTest : public testing::TestWithParam<ImageFormat> {
protected:
  /// Expects that \p deflateData, which holds more than the row data, gives the same image as the
  /// row data alone, and that no request exceeds what the file's own size explains.
  void expectSameImageInBoundedMemory(const Bytes& deflateData, std::string_view label) {
    DeflateWriter exactWriter;
    exactWriter.storedBlock(RowData(GetParam()), /*last=*/true);
    const Decoded exact = Decode(MakePng(GetParam(), exactWriter.finish()));
    ASSERT_THAT(exact.bitmap, testing::Ne(std::nullopt)) << stbi_failure_reason();

    const Bytes file = MakePng(GetParam(), deflateData);
    const Decoded actual = Decode(file);
    // The decoder copies the compressed data to a buffer of at least 4096 bytes. All other buffers
    // for these small images are smaller.
    EXPECT_THAT(actual.largestRequest, testing::Le(std::max<std::size_t>(4096, file.size())));
    ASSERT_THAT(actual.bitmap, testing::Ne(std::nullopt)) << stbi_failure_reason();
    EXPECT_THAT(actual.bitmap->dimensions, testing::Eq(GetParam().size));
    editor::tests::CompareBitmapToBitmap(
        *actual.bitmap, *exact.bitmap,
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
  EXPECT_THAT(Decode(MakePng(GetParam(), writer.finish())).bitmap, testing::Eq(std::nullopt));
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
}  // namespace donner::svg
