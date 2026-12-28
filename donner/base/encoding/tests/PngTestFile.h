#pragma once
/// @file
/// Builds PNG files for tests from their parts, and decodes them.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/base/encoding/PngDecoder.h"
#include "donner/svg/renderer/RendererImage.h"

namespace donner::tests {

using Bytes = std::vector<std::uint8_t>;

/// Contents of a header chunk.
struct PngTestFormat {
  std::uint32_t width = 1;
  std::uint32_t height = 1;
  std::uint8_t bitDepth = 8;
  std::uint8_t colorType = 0;
  bool interlaced = false;
};

/// A chunk between the header and the end of the image.
struct PngTestChunk {
  std::string_view type;  ///< Four characters, in a string literal.
  Bytes data;
};

/// Appends \p value with the highest byte first.
inline void AppendUint32(Bytes& bytes, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<std::uint8_t>(value >> shift));
  }
}

/// Appends a chunk with a checksum of 0, which the decoder does not verify.
inline void AppendPngChunk(Bytes& file, std::string_view type, const Bytes& data) {
  AppendUint32(file, static_cast<std::uint32_t>(data.size()));
  file.insert(file.end(), type.begin(), type.end());
  file.insert(file.end(), data.begin(), data.end());
  AppendUint32(file, 0);
}

/// Returns the data of a header chunk.
inline Bytes PngHeaderData(const PngTestFormat& format) {
  Bytes result;
  AppendUint32(result, format.width);
  AppendUint32(result, format.height);
  result.insert(result.end(), {format.bitDepth, format.colorType, 0, 0,
                               static_cast<std::uint8_t>(format.interlaced ? 1 : 0)});
  return result;
}

/// Returns a file with only the signature and \p chunks.
inline Bytes MakePngFromChunks(const std::vector<PngTestChunk>& chunks) {
  Bytes file = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  for (const PngTestChunk& chunk : chunks) {
    AppendPngChunk(file, chunk.type, chunk.data);
  }
  return file;
}

/// Returns a file with the header, \p chunks and the end of the image.
inline Bytes MakePng(const PngTestFormat& format, std::vector<PngTestChunk> chunks) {
  chunks.insert(chunks.begin(), PngTestChunk{"IHDR", PngHeaderData(format)});
  chunks.push_back(PngTestChunk{"IEND", {}});
  return MakePngFromChunks(chunks);
}

/// Returns \p data as a zlib stream without compression, and with a checksum of 0. The decoder
/// ignores the checksum because it comes after the last row.
inline Bytes StoredZlib(const Bytes& data) {
  constexpr std::size_t kMaxBlockSize = 65535;
  Bytes result = {0x78, 0x01};
  std::size_t offset = 0;
  do {
    const std::size_t size = std::min(kMaxBlockSize, data.size() - offset);
    const bool isLast = offset + size == data.size();
    result.insert(result.end(),
                  {static_cast<std::uint8_t>(isLast ? 1 : 0), static_cast<std::uint8_t>(size),
                   static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(~size),
                   static_cast<std::uint8_t>(~size >> 8)});
    const auto begin = data.begin() + static_cast<std::ptrdiff_t>(offset);
    result.insert(result.end(), begin, begin + static_cast<std::ptrdiff_t>(size));
    offset += size;
  } while (offset < data.size());
  AppendUint32(result, 0);
  return result;
}

/// Returns a tightly packed bitmap with unpremultiplied alpha.
inline svg::RendererBitmap MakeRgbaBitmap(Vector2i size, Bytes pixels) {
  return svg::RendererBitmap{.dimensions = size,
                             .pixels = std::move(pixels),
                             .rowBytes = static_cast<std::size_t>(size.x) * 4u,
                             .alphaType = svg::AlphaType::Unpremultiplied};
}

/// Result of \ref DecodePng.
struct DecodedPng {
  std::optional<PngDecoder::Error> error;
  svg::RendererBitmap bitmap;    ///< Empty after an error.
  std::size_t workingBytes = 0;  ///< What decoding allocated, without the output.
};

/// Decodes \p file as ImageLoader does.
inline DecodedPng DecodePng(const Bytes& file) {
  DecodedPng result;
  const std::variant<PngDecoder::Size, PngDecoder::Error> header = PngDecoder::ReadSize(file);
  if (const auto* error = std::get_if<PngDecoder::Error>(&header)) {
    result.error = *error;
    return result;
  }
  const PngDecoder::Size size = std::get<PngDecoder::Size>(header);
  Bytes pixels(std::size_t{size.width} * size.height * 4u);
  result.error = PngDecoder::Decode(file, pixels, &result.workingBytes);
  if (!result.error) {
    result.bitmap = MakeRgbaBitmap(
        Vector2i(static_cast<int>(size.width), static_cast<int>(size.height)), std::move(pixels));
  }
  return result;
}

}  // namespace donner::tests
