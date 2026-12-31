#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>

namespace donner::lottie {

/// Error returned when parsing a Lottie JSON or `.lottie` archive fails.
struct LottieError {
  /// Machine-readable failure category.
  enum class Code : std::uint8_t {
    InputTooLarge,
    InvalidArchive,
    InvalidJson,
    InvalidSchema,
    LimitExceeded,
    NonFiniteValue,
    CyclicParent,
    AnimationNotFound,
    UnsupportedFeature,
  };

  Code code = Code::InvalidSchema;  //!< Error category.
  std::string message;              //!< Human-readable diagnostic.
  std::size_t offset = 0;           //!< Byte offset in input when available.
};

/// Stream formatter for \ref LottieError::Code.
inline std::ostream& operator<<(std::ostream& os, LottieError::Code code) {
  switch (code) {
    case LottieError::Code::InputTooLarge: return os << "InputTooLarge";
    case LottieError::Code::InvalidArchive: return os << "InvalidArchive";
    case LottieError::Code::InvalidJson: return os << "InvalidJson";
    case LottieError::Code::InvalidSchema: return os << "InvalidSchema";
    case LottieError::Code::LimitExceeded: return os << "LimitExceeded";
    case LottieError::Code::NonFiniteValue: return os << "NonFiniteValue";
    case LottieError::Code::CyclicParent: return os << "CyclicParent";
    case LottieError::Code::AnimationNotFound: return os << "AnimationNotFound";
    case LottieError::Code::UnsupportedFeature: return os << "UnsupportedFeature";
  }
  return os << "Unknown";
}

}  // namespace donner::lottie
