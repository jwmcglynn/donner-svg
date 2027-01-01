#pragma once
/// @file
///
/// Bounded PSD channel decoders (Raw, PackBits RLE, ZIP, ZIP with horizontal prediction),
/// RGB/Grayscale/CMYK (8/16-bit) to sRGB conversion, and minimal zlib-backed RGBA8 PNG encoder.

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/psd_import/PsdImporter.h"

namespace donner::editor::psd_import {

/// PSD header color mode identifiers.
enum class PsdColorMode : uint16_t {
  Bitmap = 0,
  Grayscale = 1,
  Indexed = 2,
  Rgb = 3,
  Cmyk = 4,
  Multichannel = 7,
  Duotone = 8,
  Lab = 9,
};

/// Writes a human-readable name for \p mode.
inline std::ostream& operator<<(std::ostream& os, PsdColorMode mode) {
  switch (mode) {
    case PsdColorMode::Bitmap: return os << "Bitmap";
    case PsdColorMode::Grayscale: return os << "Grayscale";
    case PsdColorMode::Indexed: return os << "Indexed";
    case PsdColorMode::Rgb: return os << "Rgb";
    case PsdColorMode::Cmyk: return os << "Cmyk";
    case PsdColorMode::Multichannel: return os << "Multichannel";
    case PsdColorMode::Duotone: return os << "Duotone";
    case PsdColorMode::Lab: return os << "Lab";
  }
  return os << "Unknown";
}

/// PSD channel compression encodings.
enum class PsdCompression : uint16_t {
  Raw = 0,
  PackBitsRle = 1,
  Zip = 2,
  ZipWithPrediction = 3,
};

/// Writes a human-readable name for \p compression.
inline std::ostream& operator<<(std::ostream& os, PsdCompression compression) {
  switch (compression) {
    case PsdCompression::Raw: return os << "Raw";
    case PsdCompression::PackBitsRle: return os << "PackBitsRle";
    case PsdCompression::Zip: return os << "Zip";
    case PsdCompression::ZipWithPrediction: return os << "ZipWithPrediction";
  }
  return os << "Unknown";
}

/**
 * Decode a single planar channel payload into raw big-endian samples (`width * height * bpp`).
 *
 * @param compression Channel compression mode.
 * @param encoded Encoded channel bytes (excluding the 2-byte compression header).
 * @param width Channel width in pixels.
 * @param height Channel height in pixels.
 * @param bitDepth Bits per sample (8 or 16).
 * @param limits Resource limits enforcing per-channel, expansion-ratio, and total budgets.
 * @param totalDecompressedBytes Running counter incremented by decoded byte count.
 * @param offset File offset for diagnostics.
 * @return Decoded bytes in big-endian sample order.
 */
[[nodiscard]] Expected<std::vector<uint8_t>, PsdImportError> DecodePsdChannel(
    uint16_t compression, std::span<const uint8_t> encoded, uint32_t width, uint32_t height,
    uint16_t bitDepth, const PsdImportLimits& limits, size_t* totalDecompressedBytes,
    size_t offset);

/**
 * Decode the first \p height rows of a ZIP stream that can hold more rows after them. The rest of
 * the stream is not decoded.
 *
 * @param compression \ref PsdCompression::Zip or \ref PsdCompression::ZipWithPrediction.
 * @param encoded ZIP stream (excluding the 2-byte compression header).
 * @param width Row width in pixels.
 * @param height Number of rows to decode.
 * @param bitDepth Bits per sample (8 or 16).
 * @param limits Resource limits, which apply to the decoded rows.
 * @param totalDecompressedBytes Running counter incremented by decoded byte count.
 * @param offset File offset for diagnostics.
 * @return Decoded bytes in big-endian sample order.
 */
[[nodiscard]] Expected<std::vector<uint8_t>, PsdImportError> DecodeLeadingZipRows(
    PsdCompression compression, std::span<const uint8_t> encoded, uint32_t width, uint32_t height,
    uint16_t bitDepth, const PsdImportLimits& limits, size_t* totalDecompressedBytes,
    size_t offset);

/**
 * Decode PackBits RLE scanlines from a byte span into an exact row-major buffer.
 *
 * @param encoded Encoded PackBits data after the row-byte-count table.
 * @param rowByteCounts Per-row encoded byte lengths (size must equal \p height).
 * @param rowWidthBytes Uncompressed bytes per scanline.
 * @param offset File offset for diagnostics.
 * @return Decoded buffer of size `height * rowWidthBytes`.
 */
[[nodiscard]] Expected<std::vector<uint8_t>, PsdImportError> DecodePackBitsScanlines(
    std::span<const uint8_t> encoded, std::span<const uint16_t> rowByteCounts, size_t rowWidthBytes,
    size_t offset);

/// Normalize an 8-bit or 16-bit big-endian sample channel plane into 8-bit values `[0, 255]`.
[[nodiscard]] std::vector<uint8_t> NormalizeChannelTo8Bit(std::span<const uint8_t> raw,
                                                          uint16_t bitDepth);

/**
 * Convert separate 8-bit normalized planar channels (RGB, Grayscale, or CMYK plus optional alpha)
 * into interleaved straight RGBA8 pixels.
 *
 * @param colorMode PSD color mode (Grayscale, RGB, or CMYK).
 * @param colorPlanes Planar 8-bit color channels (1 for Grayscale, 3 for RGB, 4 for CMYK).
 * @param alphaPlane Optional 8-bit alpha channel (`channelId == -1`).
 * @param pixelCount Number of pixels (`width * height`).
 * @return Interleaved RGBA8 pixel buffer of size `pixelCount * 4`.
 */
[[nodiscard]] std::vector<uint8_t> ConvertPlanesToRgba8(
    PsdColorMode colorMode, std::span<const std::span<const uint8_t>> colorPlanes,
    std::span<const uint8_t> alphaPlane, size_t pixelCount);

/**
 * Encode straight RGBA8 pixels as a deterministic, uncompressed-filter PNG byte buffer using zlib.
 *
 * @param width Image width in pixels (must be >= 1).
 * @param height Image height in pixels (must be >= 1).
 * @param rgba Interleaved RGBA8 pixels (`width * height * 4` bytes).
 * @param maxOutputBytes Upper bound on encoded PNG size.
 * @return Encoded PNG bytes, or LimitExceeded / DecompressionFailed on failure.
 */
[[nodiscard]] Expected<std::vector<uint8_t>, PsdImportError> EncodeRgba8Png(
    uint32_t width, uint32_t height, std::span<const uint8_t> rgba, size_t maxOutputBytes);

}  // namespace donner::editor::psd_import
