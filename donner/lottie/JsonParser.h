#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <variant>

#include "donner/lottie/JsonValue.h"

namespace donner::lottie {

/// Resource caps enforced by \ref ParseJson.
struct JsonLimits {
  std::size_t maxBytes = 16u * 1024u * 1024u;             //!< Maximum input size in bytes.
  std::size_t maxDepth = 64u;                             //!< Maximum container nesting depth.
  std::size_t maxNodes = 200000u;                         //!< Maximum total JSON values parsed.
  std::size_t maxStringBytes = 4u * 1024u * 1024u;        //!< Maximum unescaped bytes per string.
  std::size_t maxTotalStringBytes = 16u * 1024u * 1024u;  //!< Maximum total string bytes.
  std::size_t maxObjectMembers = 8192u;                   //!< Maximum members in one object.
  std::size_t maxArrayElements = 65536u;                  //!< Maximum elements in one array.
};

/// Error produced when \ref ParseJson rejects an input.
struct JsonError {
  /// Machine-readable rejection category.
  enum class Code : std::uint8_t {
    InputTooLarge,
    SyntaxError,
    InvalidUtf8,
    InvalidNumber,
    NestingTooDeep,
    TooManyNodes,
    StringTooLong,
    TotalStringsTooLarge,
    TooManyObjectMembers,
    TooManyArrayElements,
    TrailingData,
  };

  Code code = Code::SyntaxError;  //!< Error category.
  std::string message;            //!< Human-readable diagnostic.
  std::size_t offset = 0;         //!< Zero-based byte offset in the input.
};

/// Stream formatter for \ref JsonError::Code.
inline std::ostream& operator<<(std::ostream& os, JsonError::Code code) {
  switch (code) {
    case JsonError::Code::InputTooLarge: return os << "InputTooLarge";
    case JsonError::Code::SyntaxError: return os << "SyntaxError";
    case JsonError::Code::InvalidUtf8: return os << "InvalidUtf8";
    case JsonError::Code::InvalidNumber: return os << "InvalidNumber";
    case JsonError::Code::NestingTooDeep: return os << "NestingTooDeep";
    case JsonError::Code::TooManyNodes: return os << "TooManyNodes";
    case JsonError::Code::StringTooLong: return os << "StringTooLong";
    case JsonError::Code::TotalStringsTooLarge: return os << "TotalStringsTooLarge";
    case JsonError::Code::TooManyObjectMembers: return os << "TooManyObjectMembers";
    case JsonError::Code::TooManyArrayElements: return os << "TooManyArrayElements";
    case JsonError::Code::TrailingData: return os << "TrailingData";
  }
  return os << "Unknown";
}

/// Whether \p code says that an input goes over one of the \ref JsonLimits. All others are errors
/// in the input.
constexpr bool IsLimit(JsonError::Code code) {
  switch (code) {
    case JsonError::Code::InputTooLarge:
    case JsonError::Code::NestingTooDeep:
    case JsonError::Code::TooManyNodes:
    case JsonError::Code::StringTooLong:
    case JsonError::Code::TotalStringsTooLarge:
    case JsonError::Code::TooManyObjectMembers:
    case JsonError::Code::TooManyArrayElements: return true;
    default: return false;
  }
}

/// Result returned by \ref ParseJson.
using JsonResult = std::variant<JsonValue, JsonError>;

/**
 * Parse untrusted UTF-8 JSON iteratively under strict RFC 8259 rules and \p limits.
 *
 * Never uses C++ exceptions or call-stack recursion. Rejects non-finite numbers, lone UTF-16
 * surrogates, invalid UTF-8 byte sequences, unescaped control characters, and trailing tokens.
 *
 * @param input UTF-8 JSON source text.
 * @param limits Resource limits applied during parsing.
 * @return Parsed \ref JsonValue on success, or \ref JsonError on failure.
 */
[[nodiscard]] JsonResult ParseJson(std::string_view input, const JsonLimits& limits = {});

}  // namespace donner::lottie
