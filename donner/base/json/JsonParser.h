#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <variant>

#include "donner/base/json/JsonValue.h"

namespace donner::json {

/// Policy for duplicate member names in one JSON object.
enum class DuplicateKeyPolicy : std::uint8_t {
  LastWins,  //!< Accept duplicate keys; \ref JsonValue::find returns the last occurrence.
  Reject,    //!< Reject duplicate keys with \ref JsonError::Code::DuplicateKey.
};

/// Stream formatter for \ref DuplicateKeyPolicy.
inline std::ostream& operator<<(std::ostream& os, DuplicateKeyPolicy policy) {
  switch (policy) {
    case DuplicateKeyPolicy::LastWins: return os << "LastWins";
    case DuplicateKeyPolicy::Reject: return os << "Reject";
  }
  return os << "Unknown";
}

/// Resource caps enforced by \ref ParseJson.
struct JsonLimits {
  std::size_t maxBytes = 16u * 1024u * 1024u;             //!< Maximum input size in bytes.
  std::size_t maxDepth = 64u;                             //!< Maximum container nesting depth.
  std::size_t maxNodes = 200000u;                         //!< Maximum total JSON values parsed.
  std::size_t maxStringBytes = 4u * 1024u * 1024u;        //!< Maximum unescaped bytes per string.
  std::size_t maxTotalStringBytes = 16u * 1024u * 1024u;  //!< Maximum total string bytes.
  std::size_t maxObjectMembers = 8192u;                   //!< Maximum members in one object.
  std::size_t maxArrayElements = 65536u;                  //!< Maximum elements in one array.
  DuplicateKeyPolicy duplicateKeys = DuplicateKeyPolicy::LastWins;  //!< Duplicate object key rule.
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
    DuplicateKey,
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
    case JsonError::Code::DuplicateKey: return os << "DuplicateKey";
    case JsonError::Code::TrailingData: return os << "TrailingData";
  }
  return os << "Unknown";
}

/// Result returned by \ref ParseJson.
using JsonResult = std::variant<JsonValue, JsonError>;

/**
 * Parse untrusted UTF-8 JSON iteratively under strict RFC 8259 rules and \p limits.
 *
 * Never uses C++ exceptions or call-stack recursion. Preserves exact signed and unsigned 64-bit
 * integer tokens when they fit, uses Donner's C-locale `NumberParser` for floating-point values,
 * and rejects non-finite numbers, lone UTF-16 surrogates, invalid UTF-8, unescaped control
 * characters, and trailing tokens.
 *
 * @param input UTF-8 JSON source text.
 * @param limits Resource limits applied during parsing.
 * @return Parsed \ref JsonValue on success, or \ref JsonError on failure.
 */
[[nodiscard]] JsonResult ParseJson(std::string_view input, const JsonLimits& limits = {});

}  // namespace donner::json
