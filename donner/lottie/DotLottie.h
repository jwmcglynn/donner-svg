#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace donner::lottie {

/// Resource limits enforced when reading a `.lottie` (dotLottie) ZIP archive.
struct DotLottieLimits {
  std::size_t maxArchiveBytes = 16u * 1024u * 1024u;            //!< Max compressed archive size.
  std::size_t maxEntries = 64u;                                 //!< Max ZIP central-dir entries.
  std::size_t maxEntryUncompressedBytes = 16u * 1024u * 1024u;  //!< Max single-entry output size.
  std::size_t maxTotalUncompressedBytes = 32u * 1024u * 1024u;  //!< Max total extracted bytes.
  std::size_t maxCompressionRatio = 100u;                       //!< Max inflated/compressed ratio.
  std::size_t compressionRatioFloorBytes = 64u * 1024u;         //!< Small-entry ratio exemption.
  std::size_t maxPathBytes = 256u;                              //!< Max entry path length.
  std::size_t maxJsonDepth = 32u;                               //!< Max `manifest.json` depth.
};

/// Error produced when reading a `.lottie` archive fails.
struct DotLottieError {
  /// Machine-readable rejection category.
  enum class Code : std::uint8_t {
    InvalidArchive,
    ArchiveTooLarge,
    UnsupportedFeature,
    TooManyEntries,
    InvalidPath,
    DuplicateEntry,
    EntryTooLarge,
    CompressionRatioExceeded,
    TotalSizeExceeded,
    DecompressionFailed,
    CrcMismatch,
    MissingManifest,
    ManifestTooComplex,
    AnimationNotFound,
  };

  Code code = Code::InvalidArchive;  //!< Error category.
  std::string message;               //!< Human-readable diagnostic.
};

/// Stream formatter for \ref DotLottieError::Code.
inline std::ostream& operator<<(std::ostream& os, DotLottieError::Code code) {
  switch (code) {
    case DotLottieError::Code::InvalidArchive: return os << "InvalidArchive";
    case DotLottieError::Code::ArchiveTooLarge: return os << "ArchiveTooLarge";
    case DotLottieError::Code::UnsupportedFeature: return os << "UnsupportedFeature";
    case DotLottieError::Code::TooManyEntries: return os << "TooManyEntries";
    case DotLottieError::Code::InvalidPath: return os << "InvalidPath";
    case DotLottieError::Code::DuplicateEntry: return os << "DuplicateEntry";
    case DotLottieError::Code::EntryTooLarge: return os << "EntryTooLarge";
    case DotLottieError::Code::CompressionRatioExceeded: return os << "CompressionRatioExceeded";
    case DotLottieError::Code::TotalSizeExceeded: return os << "TotalSizeExceeded";
    case DotLottieError::Code::DecompressionFailed: return os << "DecompressionFailed";
    case DotLottieError::Code::CrcMismatch: return os << "CrcMismatch";
    case DotLottieError::Code::MissingManifest: return os << "MissingManifest";
    case DotLottieError::Code::ManifestTooComplex: return os << "ManifestTooComplex";
    case DotLottieError::Code::AnimationNotFound: return os << "AnimationNotFound";
  }
  return os << "Unknown";
}

/// Extracted payload from a `.lottie` archive.
struct DotLottieContent {
  std::string animationId;                  //!< Selected animation identifier from manifest.
  std::vector<std::uint8_t> animationJson;  //!< Uncompressed Lottie JSON bytes.
};

/// Returns true when \p bytes start with a ZIP local-file or empty-archive signature.
[[nodiscard]] bool LooksLikeDotLottie(std::span<const std::uint8_t> bytes);

/**
 * Extract one Lottie JSON animation from an untrusted `.lottie` (dotLottie v1/v2) ZIP container.
 *
 * Supports `STORED` (method 0) and raw `DEFLATED` (method 8) entries. Rejects encrypted archives,
 * ZIP64, multi-disk archives, unsafe entry paths, CRC-32 mismatches, and entries exceeding
 * \p limits.
 *
 * @param archive Raw `.lottie` archive bytes.
 * @param animationId Optional animation id to select; empty selects the manifest's first entry.
 * @param limits Security and size limits applied to the archive.
 * @return Extracted Lottie JSON bytes or \ref DotLottieError.
 */
[[nodiscard]] std::variant<DotLottieContent, DotLottieError> ExtractDotLottieAnimation(
    std::span<const std::uint8_t> archive, std::string_view animationId = {},
    const DotLottieLimits& limits = {});

}  // namespace donner::lottie
