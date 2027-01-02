#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

namespace donner::engine {

/// Versioned XML namespace URI for SVG rig metadata and bindings.
inline constexpr std::string_view kAnimNamespaceUri = "urn:donner:anim:1";

/// Supported rig and clip format major version.
inline constexpr int kAnimFormatVersion = 1;

/// Resource limits enforced on untrusted SVG rigs and JSON clips before allocating memory.
struct AnimLimits {
  std::size_t maxInputBytes = 4u * 1024u * 1024u;  ///< Maximum raw SVG or JSON input bytes.
  std::size_t maxBones = 256u;                     ///< Maximum bones in one skeleton.
  std::size_t maxRigidBindings = 1024u;            ///< Maximum rigidly bound SVG elements.
  std::size_t maxSkinnedPaths = 256u;              ///< Maximum skinned `<path>` elements.
  std::size_t maxSkinnedPointsPerPath = 4096u;     ///< Maximum points in one skinned path.
  std::size_t maxTotalSkinnedPoints = 32768u;      ///< Maximum points across all skinned paths.
  std::size_t maxSlots = 128u;                     ///< Maximum swappable slots.
  std::size_t maxSlotOptions = 64u;                ///< Maximum options per slot.
  std::size_t maxColorVariables = 128u;            ///< Maximum named color variables.
  std::size_t maxColorBindings = 1024u;            ///< Maximum element color-variable bindings.
  std::size_t maxConstraints = 128u;               ///< Maximum IK, look-at, and spring entries.
  std::size_t maxClips = 128u;                     ///< Maximum clips in one document or library.
  std::size_t maxTracksPerClip = 256u;             ///< Maximum tracks in a single clip.
  std::size_t maxKeysPerTrack = 4096u;             ///< Maximum keys in a single track.
  std::size_t maxEventsPerClip = 512u;             ///< Maximum events in a single clip.
  std::size_t maxDrawOrderElements = 1024u;        ///< Maximum element IDs in one draw-order list.
  std::size_t maxJsonDepth = 32u;                  ///< Maximum JSON nesting depth.
  std::size_t maxJsonNodes = 100000u;              ///< Maximum JSON values in one document.
  std::size_t maxStringBytes = 65536u;             ///< Maximum bytes in a single JSON string.
};

/// Machine-readable error category returned when loading a rig or clip fails.
enum class AnimErrorCode : std::uint8_t {
  InputTooLarge,       ///< Raw input exceeded `maxInputBytes`.
  LimitExceeded,       ///< Structural count or depth exceeded `AnimLimits`.
  InvalidSyntax,       ///< Malformed SVG/XML or JSON syntax.
  UnsupportedVersion,  ///< Missing or unsupported format version.
  MissingField,        ///< Required attribute or JSON member is absent.
  InvalidValue,        ///< Non-finite, out-of-range, or wrongly typed value.
  DuplicateId,         ///< Duplicate bone, clip, slot, or constraint ID.
  UnknownReference,    ///< Reference to a missing bone, element, or slot ID.
  CycleDetected,       ///< Bone parent chain contains a cycle.
};

/// Stream formatter for \ref AnimErrorCode.
inline std::ostream& operator<<(std::ostream& os, AnimErrorCode code) {
  switch (code) {
    case AnimErrorCode::InputTooLarge: return os << "InputTooLarge";
    case AnimErrorCode::LimitExceeded: return os << "LimitExceeded";
    case AnimErrorCode::InvalidSyntax: return os << "InvalidSyntax";
    case AnimErrorCode::UnsupportedVersion: return os << "UnsupportedVersion";
    case AnimErrorCode::MissingField: return os << "MissingField";
    case AnimErrorCode::InvalidValue: return os << "InvalidValue";
    case AnimErrorCode::DuplicateId: return os << "DuplicateId";
    case AnimErrorCode::UnknownReference: return os << "UnknownReference";
    case AnimErrorCode::CycleDetected: return os << "CycleDetected";
  }
  return os << "Unknown";
}

/// Fatal load/validation error with category, human-readable message, and optional byte offset.
struct AnimError {
  AnimErrorCode code = AnimErrorCode::InvalidSyntax;  ///< Error category.
  std::string message;                                ///< Diagnostic message.
  std::size_t offset = 0;                             ///< Byte offset when applicable.

  /// Equality operator.
  bool operator==(const AnimError& other) const = default;

  /// Stream formatter for gtest output.
  friend std::ostream& operator<<(std::ostream& os, const AnimError& error) {
    return os << "AnimError(" << error.code << ", offset=" << error.offset << ", \""
              << error.message << "\")";
  }
};

/// Non-fatal diagnostic emitted while loading a rig or clip.
struct AnimDiagnostic {
  std::string message;  ///< Diagnostic description.

  /// Equality operator.
  bool operator==(const AnimDiagnostic& other) const = default;
};

}  // namespace donner::engine
