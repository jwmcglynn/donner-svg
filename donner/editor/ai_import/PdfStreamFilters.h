#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/ai_import/AiImportLimits.h"

namespace donner::editor::ai_import {

/// Parameters for PDF stream predictor reconstruction (FlateDecode / LZWDecode).
struct PredictorParams {
  int predictor = 1;         //!< 1=none, 2=TIFF, 10..15=PNG.
  int colors = 1;            //!< Number of interleaved color components per sample.
  int bitsPerComponent = 8;  //!< Bits per color component (1, 2, 4, 8, or 16).
  int columns = 1;           //!< Samples per row.
  int earlyChange = 1;       //!< LZWDecode EarlyChange parameter (0 or 1).
};

/// Specification of one PDF stream filter and its optional decode parameters.
struct StreamFilterSpec {
  std::string name;        //!< Filter name (e.g. "FlateDecode", "ASCII85Decode").
  PredictorParams params;  //!< Optional `/DecodeParms` settings.
};

/// Decode a PDF `ASCIIHexDecode` byte stream.
/// @param input Raw encoded stream bytes.
/// @param maxOutputBytes Maximum allowed decoded byte count.
[[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> DecodeAsciiHex(
    std::span<const uint8_t> input, std::size_t maxOutputBytes);

/// Decode a PDF `ASCII85Decode` byte stream.
/// @param input Raw encoded stream bytes.
/// @param maxOutputBytes Maximum allowed decoded byte count.
[[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> DecodeAscii85(
    std::span<const uint8_t> input, std::size_t maxOutputBytes);

/// Decode a PDF `LZWDecode` byte stream (MSB-first, 9..12-bit variable code width).
/// @param input Raw encoded stream bytes.
/// @param maxOutputBytes Maximum allowed decoded byte count.
/// @param earlyChange PDF `/EarlyChange` flag (1 for standard PDF default, 0 for late change).
/// @param maxExpansionRatio Maximum output/input ratio enforced once output exceeds 64 KiB.
[[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> DecodeLzw(
    std::span<const uint8_t> input, std::size_t maxOutputBytes, int earlyChange = 1,
    std::size_t maxExpansionRatio = 100u);

/// Decode a PDF `FlateDecode` (RFC 1950 zlib) byte stream with streaming bounds checks.
/// @param input Raw compressed bytes.
/// @param maxOutputBytes Maximum allowed decoded byte count.
/// @param maxExpansionRatio Maximum output/input ratio enforced once output exceeds 64 KiB.
[[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> DecodeFlate(
    std::span<const uint8_t> input, std::size_t maxOutputBytes, std::size_t maxExpansionRatio);

/// Reverse PDF TIFF (2) or PNG (10..15) row prediction after Flate/LZW decompression.
/// @param input Decompressed bytes containing predicted rows.
/// @param params Predictor parameters from `/DecodeParms`.
/// @param maxOutputBytes Maximum allowed output byte count.
[[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> ApplyPdfPredictor(
    std::span<const uint8_t> input, const PredictorParams& params, std::size_t maxOutputBytes);

/// Apply a sequence of PDF stream filters in order while enforcing aggregate decoded budgets and
/// an overall expansion ratio measured against @p input.
/// @param input Raw stream bytes.
/// @param filters Ordered filter specifications from `/Filter` and `/DecodeParms`.
/// @param limits Resource limits for decompression.
/// @param totalDecodedBytes Running aggregate of decoded bytes across the document; updated after
///   each stage.
[[nodiscard]] Expected<std::vector<uint8_t>, AiImportError> DecodeStreamFilterChain(
    std::span<const uint8_t> input, std::span<const StreamFilterSpec> filters,
    const AiImportLimits& limits, std::size_t* totalDecodedBytes);

}  // namespace donner::editor::ai_import
