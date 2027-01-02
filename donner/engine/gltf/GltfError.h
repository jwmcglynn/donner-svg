#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>

namespace donner::engine {

/// Error returned when loading or writing a glTF 2.0 / GLB asset fails.
struct GltfError {
  /// Machine-readable failure category.
  enum class Code : std::uint8_t {
    InputTooLarge,
    InvalidGlbHeader,
    InvalidJson,
    UnsupportedVersion,
    UnsupportedExtension,
    InvalidSchema,
    InvalidBuffer,
    InvalidBufferView,
    InvalidAccessor,
    InvalidSparseAccessor,
    InvalidMesh,
    InvalidMaterial,
    InvalidNode,
    CyclicNodeGraph,
    InvalidSkin,
    InvalidAnimation,
    InvalidImage,
    ImageDecodeFailed,
    ExternalUriRefused,
    FileReadFailed,
    FileWriteFailed,
    LimitExceeded,
    NonFiniteValue,
  };

  Code code = Code::InvalidSchema;  //!< Error category.
  std::string message;              //!< Human-readable diagnostic.
  std::size_t offset = 0;           //!< Byte offset in input when available.

  /// Equality operator.
  bool operator==(const GltfError&) const = default;
};

/// Stream formatter for \ref GltfError::Code.
inline std::ostream& operator<<(std::ostream& os, GltfError::Code code) {
  switch (code) {
    case GltfError::Code::InputTooLarge: return os << "InputTooLarge";
    case GltfError::Code::InvalidGlbHeader: return os << "InvalidGlbHeader";
    case GltfError::Code::InvalidJson: return os << "InvalidJson";
    case GltfError::Code::UnsupportedVersion: return os << "UnsupportedVersion";
    case GltfError::Code::UnsupportedExtension: return os << "UnsupportedExtension";
    case GltfError::Code::InvalidSchema: return os << "InvalidSchema";
    case GltfError::Code::InvalidBuffer: return os << "InvalidBuffer";
    case GltfError::Code::InvalidBufferView: return os << "InvalidBufferView";
    case GltfError::Code::InvalidAccessor: return os << "InvalidAccessor";
    case GltfError::Code::InvalidSparseAccessor: return os << "InvalidSparseAccessor";
    case GltfError::Code::InvalidMesh: return os << "InvalidMesh";
    case GltfError::Code::InvalidMaterial: return os << "InvalidMaterial";
    case GltfError::Code::InvalidNode: return os << "InvalidNode";
    case GltfError::Code::CyclicNodeGraph: return os << "CyclicNodeGraph";
    case GltfError::Code::InvalidSkin: return os << "InvalidSkin";
    case GltfError::Code::InvalidAnimation: return os << "InvalidAnimation";
    case GltfError::Code::InvalidImage: return os << "InvalidImage";
    case GltfError::Code::ImageDecodeFailed: return os << "ImageDecodeFailed";
    case GltfError::Code::ExternalUriRefused: return os << "ExternalUriRefused";
    case GltfError::Code::FileReadFailed: return os << "FileReadFailed";
    case GltfError::Code::FileWriteFailed: return os << "FileWriteFailed";
    case GltfError::Code::LimitExceeded: return os << "LimitExceeded";
    case GltfError::Code::NonFiniteValue: return os << "NonFiniteValue";
  }
  return os << "Unknown";
}

/// Stream formatter for \ref GltfError.
inline std::ostream& operator<<(std::ostream& os, const GltfError& error) {
  return os << "GltfError(" << error.code << ", \"" << error.message
            << "\", offset=" << error.offset << ")";
}

}  // namespace donner::engine
