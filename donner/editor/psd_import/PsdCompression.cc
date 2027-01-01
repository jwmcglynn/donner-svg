#include "donner/editor/psd_import/PsdCompression.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

#include "donner/base/encoding/Decompress.h"
#include "donner/editor/psd_import/PsdDescriptor.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

namespace {

constexpr size_t kMinExpansionSlackBytes = 1024;

bool CheckExpansionBudget(size_t encodedSize, size_t expectedSize, const PsdImportLimits& limits,
                          size_t* totalDecompressedBytes, size_t offset, PsdImportError* outError) {
  if (expectedSize > limits.maxDecompressedChannelBytes) {
    *outError = PsdImportError{PsdImportErrorCode::LimitExceeded, offset,
                               "Decompressed channel exceeds per-channel limit"};
    return false;
  }
  uint64_t nextTotal = 0;
  if (!CheckedAdd(*totalDecompressedBytes, expectedSize, &nextTotal) ||
      nextTotal > limits.maxTotalDecompressedBytes) {
    *outError = PsdImportError{PsdImportErrorCode::LimitExceeded, offset,
                               "Decompressed channel exceeds total decompression budget"};
    return false;
  }
  uint64_t maxFromRatio = 0;
  if (!CheckedMultiply(encodedSize, limits.maxExpansionRatio, &maxFromRatio) ||
      !CheckedAdd(maxFromRatio, kMinExpansionSlackBytes, &maxFromRatio)) {
    maxFromRatio = std::numeric_limits<uint64_t>::max();
  }
  if (expectedSize > maxFromRatio) {
    *outError = PsdImportError{PsdImportErrorCode::LimitExceeded, offset,
                               "Channel compression expansion ratio exceeds limit"};
    return false;
  }
  *totalDecompressedBytes = static_cast<size_t>(nextTotal);
  return true;
}

void UndoHorizontalPrediction(std::vector<uint8_t>* data, uint32_t width, uint32_t height,
                              uint16_t bitDepth) {
  const size_t bytesPerSample = bitDepth / 8;
  const size_t rowWidthBytes = static_cast<size_t>(width) * bytesPerSample;
  if (bytesPerSample == 1) {
    for (uint32_t y = 0; y < height; ++y) {
      uint8_t* row = data->data() + static_cast<size_t>(y) * rowWidthBytes;
      for (uint32_t x = 1; x < width; ++x) {
        row[x] = static_cast<uint8_t>(row[x] + row[x - 1]);
      }
    }
  } else if (bytesPerSample == 2) {
    for (uint32_t y = 0; y < height; ++y) {
      uint8_t* row = data->data() + static_cast<size_t>(y) * rowWidthBytes;
      for (uint32_t x = 1; x < width; ++x) {
        const size_t prevIdx = static_cast<size_t>(x - 1) * 2;
        const size_t curIdx = static_cast<size_t>(x) * 2;
        const uint16_t prev =
            static_cast<uint16_t>((static_cast<uint16_t>(row[prevIdx]) << 8) | row[prevIdx + 1]);
        const uint16_t cur =
            static_cast<uint16_t>((static_cast<uint16_t>(row[curIdx]) << 8) | row[curIdx + 1]);
        const uint16_t sum = static_cast<uint16_t>(prev + cur);
        row[curIdx] = static_cast<uint8_t>(sum >> 8);
        row[curIdx + 1] = static_cast<uint8_t>(sum & 0xFFU);
      }
    }
  }
}

void AppendU32BE(uint32_t value, std::vector<uint8_t>* out) {
  out->push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
  out->push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
  out->push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out->push_back(static_cast<uint8_t>(value & 0xFFU));
}

void AppendPngChunk(std::string_view type, std::span<const uint8_t> data,
                    std::vector<uint8_t>* out) {
  AppendU32BE(static_cast<uint32_t>(data.size()), out);
  const size_t typeStart = out->size();
  for (char ch : type) {
    out->push_back(static_cast<uint8_t>(ch));
  }
  out->insert(out->end(), data.begin(), data.end());
  uLong crc = crc32(0L, Z_NULL, 0);
  crc = crc32(crc, out->data() + typeStart, static_cast<uInt>(type.size() + data.size()));
  AppendU32BE(static_cast<uint32_t>(crc), out);
}

Expected<void, PsdImportError> DecodePackBitsCommand(std::span<const uint8_t> rowSrc, uint8_t* dst,
                                                     size_t rowWidthBytes, size_t* inIdx,
                                                     size_t* outCol, size_t errorOffset) {
  const int8_t n = static_cast<int8_t>(rowSrc[(*inIdx)++]);
  if (n >= 0) {
    const size_t count = static_cast<size_t>(n) + 1;
    if (count > rowSrc.size() - *inIdx || count > rowWidthBytes - *outCol) {
      return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, errorOffset,
                                       "PackBits literal run exceeds row bounds"});
    }
    std::copy_n(rowSrc.data() + *inIdx, count, dst + *outCol);
    *inIdx += count;
    *outCol += count;
    return {};
  }
  if (n > -128) {
    const size_t count = static_cast<size_t>(1 - static_cast<int>(n));
    if (*inIdx >= rowSrc.size() || count > rowWidthBytes - *outCol) {
      return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, errorOffset,
                                       "PackBits repeat run exceeds row bounds"});
    }
    std::fill_n(dst + *outCol, count, rowSrc[(*inIdx)++]);
    *outCol += count;
  }
  return {};
}

Expected<void, PsdImportError> DecodePackBitsRow(std::span<const uint8_t> rowSrc, uint8_t* dst,
                                                 size_t rowWidthBytes, size_t errorOffset) {
  size_t inIdx = 0;
  size_t outCol = 0;
  while (inIdx < rowSrc.size()) {
    if (auto status =
            DecodePackBitsCommand(rowSrc, dst, rowWidthBytes, &inIdx, &outCol, errorOffset);
        !status) {
      return status;
    }
  }
  if (outCol != rowWidthBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, errorOffset,
                                     "PackBits scanline decoded to unexpected width"});
  }
  return {};
}

Expected<std::vector<uint8_t>, PsdImportError> DecodePackBitsChannel(
    std::span<const uint8_t> encoded, uint32_t height, size_t rowWidthBytes, size_t offset) {
  uint64_t tableBytes = 0;
  if (!CheckedMultiply(height, 2, &tableBytes) || tableBytes > encoded.size()) {
    return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, offset,
                                     "Truncated PackBits row byte-count table"});
  }
  ByteReader tableReader(encoded.subspan(0, static_cast<size_t>(tableBytes)), offset);
  std::vector<uint16_t> rowCounts;
  rowCounts.reserve(height);
  for (uint32_t y = 0; y < height; ++y) {
    const auto count = tableReader.readU16BE();
    if (!count) {
      return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, offset,
                                       "Truncated PackBits row byte count"});
    }
    rowCounts.push_back(*count);
  }
  return DecodePackBitsScanlines(encoded.subspan(static_cast<size_t>(tableBytes)), rowCounts,
                                 rowWidthBytes, offset + static_cast<size_t>(tableBytes));
}

Expected<std::vector<uint8_t>, PsdImportError> DecodeZipChannel(
    uint16_t compression, std::span<const uint8_t> encoded, uint32_t width, uint32_t height,
    uint16_t bitDepth, size_t expectedBytes, size_t offset) {
  const std::string_view compressedView(reinterpret_cast<const char*>(encoded.data()),
                                        encoded.size());
  auto inflated = Decompress::Zlib(compressedView, expectedBytes);
  if (!inflated.hasResult()) {
    return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, offset,
                                     "ZIP channel decompression failed"});
  }
  std::vector<uint8_t> decoded = std::move(inflated.result());
  if (compression == static_cast<uint16_t>(PsdCompression::ZipWithPrediction)) {
    UndoHorizontalPrediction(&decoded, width, height, bitDepth);
  }
  return decoded;
}

/// Inflates the first bytes of the zlib stream \p encoded into all of \p output. Returns false if
/// the stream is damaged or ends too early.
bool InflateLeadingBytes(std::span<const uint8_t> encoded, std::span<uint8_t> output) {
  if (encoded.size() > std::numeric_limits<uInt>::max() ||
      output.size() > std::numeric_limits<uInt>::max()) {
    return false;
  }
  z_stream stream{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): zlib API requires a non-const pointer
  stream.next_in = const_cast<Bytef*>(encoded.data());
  stream.avail_in = static_cast<uInt>(encoded.size());
  stream.next_out = output.data();
  stream.avail_out = static_cast<uInt>(output.size());
  if (inflateInit(&stream) != Z_OK) {
    return false;
  }
  const int status = inflate(&stream, Z_SYNC_FLUSH);
  inflateEnd(&stream);
  return (status == Z_OK || status == Z_STREAM_END) && stream.avail_out == 0;
}

bool HasColorPlanes(std::span<const std::span<const uint8_t>> planes, size_t required,
                    size_t pixelCount) {
  if (planes.size() < required) {
    return false;
  }
  for (size_t i = 0; i < required; ++i) {
    if (planes[i].size() != pixelCount) {
      return false;
    }
  }
  return true;
}

PsdRgba8 ConvertPixel(PsdColorMode colorMode, std::span<const std::span<const uint8_t>> colorPlanes,
                      size_t index, size_t pixelCount, uint8_t alpha) {
  if (colorMode == PsdColorMode::Grayscale && HasColorPlanes(colorPlanes, 1, pixelCount)) {
    const uint8_t v = colorPlanes[0][index];
    return PsdRgba8{v, v, v, alpha};
  }
  if (colorMode == PsdColorMode::Rgb && HasColorPlanes(colorPlanes, 3, pixelCount)) {
    return PsdRgba8{colorPlanes[0][index], colorPlanes[1][index], colorPlanes[2][index], alpha};
  }
  if (colorMode == PsdColorMode::Cmyk && HasColorPlanes(colorPlanes, 4, pixelCount)) {
    // SPEC: Adobe PSD CMYK samples are inverted ink values (0 = 100% ink, 255 = 0% ink).
    const double c = 1.0 - static_cast<double>(colorPlanes[0][index]) / 255.0;
    const double m = 1.0 - static_cast<double>(colorPlanes[1][index]) / 255.0;
    const double y = 1.0 - static_cast<double>(colorPlanes[2][index]) / 255.0;
    const double k = 1.0 - static_cast<double>(colorPlanes[3][index]) / 255.0;
    return CmykToSrgb(c, m, y, k, alpha);
  }
  return PsdRgba8{0, 0, 0, alpha};
}

Expected<std::vector<uint8_t>, PsdImportError> BuildPngScanlines(uint32_t width, uint32_t height,
                                                                 std::span<const uint8_t> rgba) {
  const size_t rowBytes = static_cast<size_t>(width) * 4;
  uint64_t rawSize = 0;
  if (!CheckedMultiply(height, rowBytes + 1, &rawSize) ||
      rawSize > std::numeric_limits<uLong>::max()) {
    return Unexpected(
        PsdImportError{PsdImportErrorCode::LimitExceeded, 0, "PNG scanline buffer exceeds limits"});
  }
  std::vector<uint8_t> scanlines(static_cast<size_t>(rawSize));
  for (uint32_t y = 0; y < height; ++y) {
    const size_t dstOff = static_cast<size_t>(y) * (rowBytes + 1);
    const size_t srcOff = static_cast<size_t>(y) * rowBytes;
    scanlines[dstOff] = 0;
    std::copy_n(rgba.data() + srcOff, rowBytes, scanlines.data() + dstOff + 1);
  }
  return scanlines;
}

}  // namespace

Expected<std::vector<uint8_t>, PsdImportError> DecodePackBitsScanlines(
    std::span<const uint8_t> encoded, std::span<const uint16_t> rowByteCounts, size_t rowWidthBytes,
    size_t offset) {
  uint64_t totalOutputBytes = 0;
  if (!CheckedMultiply(rowByteCounts.size(), rowWidthBytes, &totalOutputBytes)) {
    return Unexpected(
        PsdImportError{PsdImportErrorCode::LimitExceeded, offset, "PackBits output size overflow"});
  }
  std::vector<uint8_t> out(static_cast<size_t>(totalOutputBytes));
  size_t srcPos = 0;
  for (size_t row = 0; row < rowByteCounts.size(); ++row) {
    const size_t rowLen = rowByteCounts[row];
    if (rowLen > encoded.size() - srcPos) {
      return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, offset + srcPos,
                                       "PackBits scanline exceeds encoded buffer"});
    }
    const std::span<const uint8_t> rowSrc = encoded.subspan(srcPos, rowLen);
    srcPos += rowLen;
    if (auto status = DecodePackBitsRow(rowSrc, out.data() + row * rowWidthBytes, rowWidthBytes,
                                        offset + srcPos);
        !status) {
      return Unexpected(std::move(status).error());
    }
  }
  return out;
}

namespace {

Expected<std::vector<uint8_t>, PsdImportError> DispatchChannelDecoder(
    uint16_t compression, std::span<const uint8_t> encoded, uint32_t width, uint32_t height,
    uint16_t bitDepth, size_t rowWidthBytes, size_t expectedBytes, size_t offset) {
  if (compression == static_cast<uint16_t>(PsdCompression::Raw)) {
    return std::vector<uint8_t>(encoded.begin(),
                                encoded.begin() + static_cast<ptrdiff_t>(expectedBytes));
  }
  if (compression == static_cast<uint16_t>(PsdCompression::PackBitsRle)) {
    return DecodePackBitsChannel(encoded, height, rowWidthBytes, offset);
  }
  if (compression == static_cast<uint16_t>(PsdCompression::Zip) ||
      compression == static_cast<uint16_t>(PsdCompression::ZipWithPrediction)) {
    return DecodeZipChannel(compression, encoded, width, height, bitDepth, expectedBytes, offset);
  }
  return Unexpected(PsdImportError{PsdImportErrorCode::UnsupportedCompression, offset,
                                   "Unsupported PSD channel compression code"});
}

}  // namespace

Expected<std::vector<uint8_t>, PsdImportError> DecodePsdChannel(
    uint16_t compression, std::span<const uint8_t> encoded, uint32_t width, uint32_t height,
    uint16_t bitDepth, const PsdImportLimits& limits, size_t* totalDecompressedBytes,
    size_t offset) {
  if (bitDepth != 8 && bitDepth != 16) {
    return Unexpected(PsdImportError{PsdImportErrorCode::UnsupportedBitDepth, offset,
                                     "Unsupported channel bit depth"});
  }
  uint64_t rowWidthBytes64 = 0;
  uint64_t expectedBytes64 = 0;
  if (!CheckedMultiply(width, bitDepth / 8, &rowWidthBytes64) ||
      !CheckedMultiply(rowWidthBytes64, height, &expectedBytes64)) {
    return Unexpected(
        PsdImportError{PsdImportErrorCode::LimitExceeded, offset, "Channel byte count overflow"});
  }
  const size_t expectedBytes = static_cast<size_t>(expectedBytes64);
  if (expectedBytes == 0) {
    return std::vector<uint8_t>{};
  }
  if (compression == static_cast<uint16_t>(PsdCompression::Raw) && encoded.size() < expectedBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, offset,
                                     "Truncated raw channel data"});
  }
  PsdImportError budgetError;
  if (!CheckExpansionBudget(encoded.size(), expectedBytes, limits, totalDecompressedBytes, offset,
                            &budgetError)) {
    return Unexpected(budgetError);
  }
  return DispatchChannelDecoder(compression, encoded, width, height, bitDepth,
                                static_cast<size_t>(rowWidthBytes64), expectedBytes, offset);
}

Expected<std::vector<uint8_t>, PsdImportError> DecodeLeadingZipRows(
    PsdCompression compression, std::span<const uint8_t> encoded, uint32_t width, uint32_t height,
    uint16_t bitDepth, const PsdImportLimits& limits, size_t* totalDecompressedBytes,
    size_t offset) {
  uint64_t rowWidthBytes = 0;
  uint64_t decodedBytes = 0;
  if (!CheckedMultiply(width, bitDepth / 8, &rowWidthBytes) ||
      !CheckedMultiply(rowWidthBytes, height, &decodedBytes)) {
    return Unexpected(
        PsdImportError{PsdImportErrorCode::LimitExceeded, offset, "ZIP byte count overflow"});
  }
  PsdImportError budgetError;
  if (!CheckExpansionBudget(encoded.size(), static_cast<size_t>(decodedBytes), limits,
                            totalDecompressedBytes, offset, &budgetError)) {
    return Unexpected(budgetError);
  }
  std::vector<uint8_t> rows(static_cast<size_t>(decodedBytes));
  if (!InflateLeadingBytes(encoded, rows)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, offset,
                                     "ZIP channel decompression failed"});
  }
  if (compression == PsdCompression::ZipWithPrediction) {
    UndoHorizontalPrediction(&rows, width, height, bitDepth);
  }
  return rows;
}

std::vector<uint8_t> NormalizeChannelTo8Bit(std::span<const uint8_t> raw, uint16_t bitDepth) {
  if (bitDepth == 8) {
    return std::vector<uint8_t>(raw.begin(), raw.end());
  }
  const size_t sampleCount = raw.size() / 2;
  std::vector<uint8_t> out(sampleCount);
  for (size_t i = 0; i < sampleCount; ++i) {
    const uint16_t sample =
        static_cast<uint16_t>((static_cast<uint16_t>(raw[i * 2]) << 8) | raw[i * 2 + 1]);
    // SPEC: Adobe PSD file format stores 16-bit channel samples in [0, 65535].
    out[i] = static_cast<uint8_t>((static_cast<uint32_t>(sample) * 255U + 32767U) / 65535U);
  }
  return out;
}

std::vector<uint8_t> ConvertPlanesToRgba8(PsdColorMode colorMode,
                                          std::span<const std::span<const uint8_t>> colorPlanes,
                                          std::span<const uint8_t> alphaPlane, size_t pixelCount) {
  std::vector<uint8_t> rgba(pixelCount * 4, 255);
  const bool hasAlpha = (alphaPlane.size() == pixelCount);
  for (size_t i = 0; i < pixelCount; ++i) {
    const uint8_t a = hasAlpha ? alphaPlane[i] : 255;
    const PsdRgba8 px = ConvertPixel(colorMode, colorPlanes, i, pixelCount, a);
    rgba[i * 4 + 0] = px.r;
    rgba[i * 4 + 1] = px.g;
    rgba[i * 4 + 2] = px.b;
    rgba[i * 4 + 3] = px.a;
  }
  return rgba;
}

Expected<std::vector<uint8_t>, PsdImportError> EncodeRgba8Png(uint32_t width, uint32_t height,
                                                              std::span<const uint8_t> rgba,
                                                              size_t maxOutputBytes) {
  uint64_t expectedPixels = 0;
  uint64_t expectedRgba = 0;
  if (width == 0 || height == 0 || !CheckedMultiply(width, height, &expectedPixels) ||
      !CheckedMultiply(expectedPixels, 4, &expectedRgba) || rgba.size() != expectedRgba) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, 0,
                                     "Invalid RGBA buffer dimensions for PNG encoding"});
  }
  auto scanlines = BuildPngScanlines(width, height, rgba);
  if (!scanlines) {
    return Unexpected(std::move(scanlines).error());
  }
  uLongf compressedCap = compressBound(static_cast<uLong>(scanlines->size()));
  std::vector<uint8_t> compressed(compressedCap);
  if (compress2(compressed.data(), &compressedCap, scanlines->data(),
                static_cast<uLong>(scanlines->size()), Z_DEFAULT_COMPRESSION) != Z_OK) {
    return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, 0,
                                     "Failed to compress PNG image data"});
  }
  compressed.resize(compressedCap);

  // INVARIANT: PNG layout is 8-byte signature + 25-byte IHDR + (12 + IDAT) + 12-byte IEND.
  uint64_t totalPngBytes = 0;
  if (!CheckedAdd(8 + 25 + 12 + 12, compressed.size(), &totalPngBytes) ||
      totalPngBytes > maxOutputBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, 0,
                                     "Encoded PNG exceeds embedded raster budget"});
  }
  std::vector<uint8_t> png;
  png.reserve(static_cast<size_t>(totalPngBytes));
  static constexpr std::array<uint8_t, 8> kPngSignature = {137, 80, 78, 71, 13, 10, 26, 10};
  png.insert(png.end(), kPngSignature.begin(), kPngSignature.end());
  std::vector<uint8_t> ihdr;
  ihdr.reserve(13);
  AppendU32BE(width, &ihdr);
  AppendU32BE(height, &ihdr);
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
  AppendPngChunk("IHDR", ihdr, &png);
  AppendPngChunk("IDAT", compressed, &png);
  AppendPngChunk("IEND", {}, &png);
  return png;
}

}  // namespace donner::editor::psd_import
