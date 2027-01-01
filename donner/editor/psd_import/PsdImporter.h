#pragma once
/// @file
///
/// Editor-only Adobe Photoshop (.psd) importer converting bounded binary PSD streams into
/// editable Donner SVG documents.

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"

namespace donner::editor::psd_import {

/// Resource caps enforced while parsing and converting untrusted `.psd` input.
struct PsdImportLimits {
  size_t maxInputBytes = 64ULL * 1024 * 1024;
  uint32_t maxWidth = 8192;
  uint32_t maxHeight = 8192;
  uint64_t maxPixels = 16'777'216ULL;
  size_t maxLayers = 512;
  size_t maxChannelsPerLayer = 16;
  size_t maxGroupDepth = 32;
  size_t maxColorModeDataBytes = 1ULL * 1024 * 1024;
  size_t maxImageResourcesBytes = 16ULL * 1024 * 1024;
  size_t maxImageResources = 1024;
  size_t maxLayerAndMaskBytes = 64ULL * 1024 * 1024;
  size_t maxAdditionalLayerInfoBlocks = 64;
  size_t maxGlobalAdditionalInfoBlocks = 128;
  size_t maxDescriptorDepth = 16;
  size_t maxDescriptorItems = 1024;
  size_t maxTotalDescriptorItems = 8192;
  size_t maxRawDescriptorBytes = 256ULL * 1024;
  size_t maxTotalRawDescriptorBytes = 1024ULL * 1024;
  size_t maxStringBytes = 64ULL * 1024;
  size_t maxPathRecords = 4096;
  size_t maxPathSubpaths = 512;
  size_t maxPathKnots = 4096;
  size_t maxGradientStops = 64;
  size_t maxEffectsPerLayer = 32;
  size_t maxFilterPrimitives = 32;
  size_t maxDecompressedChannelBytes = 64ULL * 1024 * 1024;
  size_t maxTotalDecompressedBytes = 128ULL * 1024 * 1024;
  /// RGBA bytes that all layer images and masks keep in memory until conversion ends. Checked after
  /// each layer, so one more layer of \ref maxRasterEmbedPixels can be decoded above it.
  size_t maxTotalLayerPixelBytes = 256ULL * 1024 * 1024;
  /// Decoded bytes per encoded byte of one channel. The default is the most that deflate can reach,
  /// because flat 16-bit channels come close to it.
  size_t maxExpansionRatio = 1032;
  uint64_t maxRasterEmbedPixels = 4'194'304ULL;
  size_t maxTotalRasterEmbedBytes = 32ULL * 1024 * 1024;
  size_t maxOutputSvgBytes = 48ULL * 1024 * 1024;
  size_t maxWarnings = 256;
};

/// Returns limits for the browser editor, whose WebAssembly memory has a small fixed size and which
/// saves at most 8 MiB of SVG.
[[nodiscard]] PsdImportLimits BrowserPsdImportLimits();

/// Error classification returned when a `.psd` import fails closed.
enum class PsdImportErrorCode : uint8_t {
  EmptyInput,
  InputTooLarge,
  InvalidSignature,
  UnsupportedVersion,
  UnsupportedColorMode,
  UnsupportedBitDepth,
  MalformedHeader,
  MalformedColorModeData,
  MalformedImageResources,
  MalformedLayerSection,
  UnsupportedCompression,
  DecompressionFailed,
  LimitExceeded,
  OutputTooLarge,
};

/// Writes a human-readable name for \p code.
inline std::ostream& operator<<(std::ostream& os, PsdImportErrorCode code) {
  switch (code) {
    case PsdImportErrorCode::EmptyInput: return os << "EmptyInput";
    case PsdImportErrorCode::InputTooLarge: return os << "InputTooLarge";
    case PsdImportErrorCode::InvalidSignature: return os << "InvalidSignature";
    case PsdImportErrorCode::UnsupportedVersion: return os << "UnsupportedVersion";
    case PsdImportErrorCode::UnsupportedColorMode: return os << "UnsupportedColorMode";
    case PsdImportErrorCode::UnsupportedBitDepth: return os << "UnsupportedBitDepth";
    case PsdImportErrorCode::MalformedHeader: return os << "MalformedHeader";
    case PsdImportErrorCode::MalformedColorModeData: return os << "MalformedColorModeData";
    case PsdImportErrorCode::MalformedImageResources: return os << "MalformedImageResources";
    case PsdImportErrorCode::MalformedLayerSection: return os << "MalformedLayerSection";
    case PsdImportErrorCode::UnsupportedCompression: return os << "UnsupportedCompression";
    case PsdImportErrorCode::DecompressionFailed: return os << "DecompressionFailed";
    case PsdImportErrorCode::LimitExceeded: return os << "LimitExceeded";
    case PsdImportErrorCode::OutputTooLarge: return os << "OutputTooLarge";
  }
  return os << "Unknown";
}

/// Structured failure returned by \ref ImportPsdToSvg.
struct PsdImportError {
  PsdImportErrorCode code = PsdImportErrorCode::MalformedHeader;
  size_t offset = 0;
  std::string message;

  bool operator==(const PsdImportError& other) const = default;
};

/// Writes \p error for diagnostics and test output.
inline std::ostream& operator<<(std::ostream& os, const PsdImportError& error) {
  return os << error.code << " at offset " << error.offset << ": " << error.message;
}

/// Non-fatal diagnostic emitted when a construct is approximated or omitted.
struct PsdImportWarning {
  std::string code;
  std::string message;

  bool operator==(const PsdImportWarning& other) const = default;
};

/// Writes \p warning for diagnostics and test output.
inline std::ostream& operator<<(std::ostream& os, const PsdImportWarning& warning) {
  return os << "[" << warning.code << "] " << warning.message;
}

/// Successful SVG conversion output.
struct PsdImportResult {
  std::string svg;
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<PsdImportWarning> warnings;
};

/// Configuration controlling `.psd` conversion behavior and safety limits.
struct PsdImportOptions {
  PsdImportLimits limits;
  bool embedRasterLayers = true;
  bool importTextLayers = true;
  bool importGlobalPathsAsHidden = false;
};

/**
 * Checks whether \p bytes begins with a Photoshop header: `8BPS` and version 1 (`.psd`) or
 * version 2 (`.psb`). \ref ImportPsdToSvg rejects version 2 with an error that names the format.
 *
 * @param bytes Input byte buffer.
 * @return True if the signature and version match.
 */
[[nodiscard]] bool IsPsdData(std::span<const uint8_t> bytes);

/**
 * Parses and converts an untrusted `.psd` byte buffer into an editable SVG document.
 *
 * @param bytes Complete `.psd` file bytes.
 * @param options Conversion options and resource caps.
 * @return Converted SVG result on success, or a structured error on failure.
 */
[[nodiscard]] Expected<PsdImportResult, PsdImportError> ImportPsdToSvg(
    std::span<const uint8_t> bytes, const PsdImportOptions& options = {});

}  // namespace donner::editor::psd_import
