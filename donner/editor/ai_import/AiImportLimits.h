#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

namespace donner::editor::ai_import {

/// Resource limits enforced while parsing untrusted PDF-compatible `.ai` files.
///
/// Output limits default below `donner::xml::XMLParser::Options` defaults (65,536 elements and
/// 16 MiB) so imported SVG parses through the editor's default parser configuration.
struct AiImportLimits {
  std::size_t maxInputBytes = 32u * 1024u * 1024u;
  std::size_t maxObjects = 200'000u;
  std::size_t maxXrefEntries = 200'000u;
  std::size_t maxXrefChainDepth = 32u;
  std::size_t maxObjectStreamObjects = 200'000u;
  std::size_t maxDictEntries = 4'096u;
  std::size_t maxArrayElements = 65'536u;
  std::size_t maxStringBytes = 1024u * 1024u;
  std::size_t maxNameBytes = 1'024u;
  std::size_t maxNestingDepth = 64u;
  std::size_t maxStreamCompressedBytes = 32u * 1024u * 1024u;
  std::size_t maxStreamDecodedBytes = 64u * 1024u * 1024u;
  std::size_t maxTotalDecodedBytes = 128u * 1024u * 1024u;
  std::size_t maxExpansionRatio = 100u;
  std::size_t maxFilterChainLength = 8u;
  std::size_t maxOperators = 500'000u;
  std::size_t maxPathSegments = 60'000u;
  std::size_t maxElements = 60'000u;
  std::size_t maxSvgOutputBytes = 15u * 1024u * 1024u;
  std::size_t maxIndirectRefDepth = 16u;
  std::size_t maxFunctionNodes = 256u;
  std::size_t maxFunctionStackDepth = 64u;
  std::size_t maxFunctionOps = 1'024u;
  std::size_t maxDeviceNColorants = 32u;
  std::size_t maxPagesVisited = 10'000u;
  std::size_t maxCmapEntries = 65'536u;
  std::size_t maxShadingStops = 32u;
  std::size_t maxImageDimension = 4'096u;
  std::size_t maxImagePixels = 16'000'000u;
  std::size_t maxImageBytes = 8u * 1024u * 1024u;
  std::size_t pageIndex = 0u;
};

/// Failure category returned by the `.ai` importer.
enum class AiImportErrorCode : std::uint8_t {
  EmptyInput,
  InputTooLarge,
  LegacyPostScriptUnsupported,
  NotPdfCompatible,
  EncryptedPdfUnsupported,
  MalformedPdf,
  UnsupportedFilter,
  DecompressionFailed,
  LimitExceeded,
  MissingPage,
  SerializationFailed,
};

/// Returns a short stable label for @p code.
inline std::ostream& operator<<(std::ostream& os, AiImportErrorCode code) {
  switch (code) {
    case AiImportErrorCode::EmptyInput: return os << "EmptyInput";
    case AiImportErrorCode::InputTooLarge: return os << "InputTooLarge";
    case AiImportErrorCode::LegacyPostScriptUnsupported: return os << "LegacyPostScriptUnsupported";
    case AiImportErrorCode::NotPdfCompatible: return os << "NotPdfCompatible";
    case AiImportErrorCode::EncryptedPdfUnsupported: return os << "EncryptedPdfUnsupported";
    case AiImportErrorCode::MalformedPdf: return os << "MalformedPdf";
    case AiImportErrorCode::UnsupportedFilter: return os << "UnsupportedFilter";
    case AiImportErrorCode::DecompressionFailed: return os << "DecompressionFailed";
    case AiImportErrorCode::LimitExceeded: return os << "LimitExceeded";
    case AiImportErrorCode::MissingPage: return os << "MissingPage";
    case AiImportErrorCode::SerializationFailed: return os << "SerializationFailed";
  }
  return os << "Unknown";
}

/// Fatal import error with a category, user-facing explanation, and optional byte offset.
struct AiImportError {
  AiImportErrorCode code = AiImportErrorCode::MalformedPdf;  //!< Error category.
  std::string message;                                       //!< Human-readable reason.
  std::size_t offset = 0u;                                   //!< Byte offset in input, if known.

  /// Equality comparison.
  bool operator==(const AiImportError& other) const = default;

  /// Stream output operator.
  friend std::ostream& operator<<(std::ostream& os, const AiImportError& error) {
    return os << error.code << " at offset " << error.offset << ": " << error.message;
  }
};

/// Non-fatal diagnostic recorded during conversion.
struct AiImportWarning {
  std::string message;  //!< Human-readable warning text.

  /// Equality comparison.
  bool operator==(const AiImportWarning& other) const = default;
};

/// Result of converting a PDF-compatible `.ai` file to editable SVG.
struct AiImportResult {
  std::string svg;                        //!< Well-formed SVG XML text.
  double width = 0.0;                     //!< Artboard width in PDF points.
  double height = 0.0;                    //!< Artboard height in PDF points.
  std::vector<AiImportWarning> warnings;  //!< Non-fatal import warnings.
};

}  // namespace donner::editor::ai_import
