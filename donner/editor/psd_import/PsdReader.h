#pragma once
/// @file
///
/// Bounds-checked big-endian binary reader and UTF-16BE string utilities for `.psd` parsing.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "donner/base/Utils.h"

namespace donner::editor::psd_import {

/// Four-character ASCII signature tag (`8BPS`, `8BIM`, `SoCo`, etc.).
struct FourCC {
  std::array<char, 4> chars{'\0', '\0', '\0', '\0'};

  /// Construct from a 4-character literal or string.
  static constexpr FourCC FromLiteral(const char (&lit)[5]) {
    return FourCC{{lit[0], lit[1], lit[2], lit[3]}};
  }

  /// View the four bytes as a string_view.
  [[nodiscard]] std::string_view view() const UTILS_LIFETIME_BOUND {
    return std::string_view(chars.data(), chars.size());
  }

  /// Returns an owned 4-character string.
  [[nodiscard]] std::string str() const { return std::string(chars.data(), chars.size()); }

  bool operator==(const FourCC& other) const = default;
  bool operator==(std::string_view other) const { return other.size() == 4 && view() == other; }
};

/// Safe overflow-checked multiplication for size calculations.
[[nodiscard]] bool CheckedMultiply(uint64_t a, uint64_t b, uint64_t* out);

/// Safe overflow-checked addition for offset/size calculations.
[[nodiscard]] bool CheckedAdd(uint64_t a, uint64_t b, uint64_t* out);

/// Decode big-endian UTF-16 bytes into valid UTF-8, replacing malformed surrogates with U+FFFD.
///
/// @param bytes UTF-16BE byte buffer.
/// @param maxOutputBytes Maximum UTF-8 bytes allowed in the returned string.
/// @param hadReplacement Set to true if any invalid code unit or surrogate was replaced.
/// @return UTF-8 string on success, or `std::nullopt` if the decoded length exceeds
///   \p maxOutputBytes or \p bytes has an odd length.
[[nodiscard]] std::optional<std::string> DecodeUtf16BeToUtf8(std::span<const uint8_t> bytes,
                                                             size_t maxOutputBytes,
                                                             bool* hadReplacement = nullptr);

/// Sanitize arbitrary bytes into valid UTF-8 without forbidden XML 1.0 control characters.
///
/// @param input Raw UTF-8 or Latin-1-like string bytes.
/// @param hadReplacement Set to true if any control character or invalid byte was replaced.
/// @return XML-1.0-representable UTF-8 string.
[[nodiscard]] std::string SanitizeForXml(std::string_view input, bool* hadReplacement = nullptr);

/// Non-owning big-endian cursor over an immutable byte span.
class ByteReader {
public:
  /**
   * Construct a reader over \p data with optional base offset for diagnostics.
   *
   * @param data Byte span to read from.
   * @param baseOffset Byte offset of \p data[0] within the outer `.psd` file.
   */
  explicit ByteReader(std::span<const uint8_t> data, size_t baseOffset = 0)
      : data_(data), baseOffset_(baseOffset) {}

  /// Current position relative to the start of this reader's slice.
  [[nodiscard]] size_t position() const { return pos_; }

  /// Current position relative to the start of the outer `.psd` buffer.
  [[nodiscard]] size_t absoluteOffset() const { return baseOffset_ + pos_; }

  /// Total length of this reader's slice.
  [[nodiscard]] size_t size() const { return data_.size(); }

  /// Remaining unread bytes in this reader's slice.
  [[nodiscard]] size_t remaining() const { return data_.size() - pos_; }

  /// Returns true when all bytes in this slice have been consumed.
  [[nodiscard]] bool eof() const { return pos_ >= data_.size(); }

  /// Returns true if \p count bytes remain unread.
  [[nodiscard]] bool hasRemaining(size_t count) const { return count <= remaining(); }

  /// Seek to \p position within this slice.
  [[nodiscard]] bool seek(size_t position);

  /// Advance cursor by \p count bytes if available.
  [[nodiscard]] bool skip(size_t count);

  /// Read \p count bytes as a sub-span and advance the cursor.
  [[nodiscard]] std::optional<std::span<const uint8_t>> readBytes(size_t count);

  /// Create a bounded sub-reader spanning the next \p count bytes and advance the cursor.
  [[nodiscard]] std::optional<ByteReader> readSlice(size_t count);

  /// Read an unsigned 8-bit integer.
  [[nodiscard]] std::optional<uint8_t> readU8();

  /// Read a signed 8-bit integer.
  [[nodiscard]] std::optional<int8_t> readI8();

  /// Read a big-endian unsigned 16-bit integer.
  [[nodiscard]] std::optional<uint16_t> readU16BE();

  /// Read a big-endian signed 16-bit integer.
  [[nodiscard]] std::optional<int16_t> readI16BE();

  /// Read a big-endian unsigned 32-bit integer.
  [[nodiscard]] std::optional<uint32_t> readU32BE();

  /// Read a big-endian signed 32-bit integer.
  [[nodiscard]] std::optional<int32_t> readI32BE();

  /// Read a big-endian unsigned 64-bit integer.
  [[nodiscard]] std::optional<uint64_t> readU64BE();

  /// Read a big-endian IEEE 754 double.
  [[nodiscard]] std::optional<double> readF64BE();

  /// Read a 4-byte ASCII signature tag.
  [[nodiscard]] std::optional<FourCC> readFourCC();

  /**
   * Read a Pascal string (1-byte length followed by bytes) padded so total consumed length is a
   * multiple of \p padMultiple.
   *
   * @param padMultiple Padding alignment (must be >= 1; typically 2 or 4 in PSD).
   * @return Raw string bytes (without padding).
   */
  [[nodiscard]] std::optional<std::string> readPascalString(size_t padMultiple);

  /**
   * Read an Adobe Unicode string (4-byte UTF-16 code-unit count followed by UTF-16BE bytes) and
   * convert to UTF-8.
   *
   * @param maxOutputBytes Maximum UTF-8 bytes allowed.
   * @param hadReplacement Optional flag set if invalid surrogates were replaced.
   * @return Decoded UTF-8 string on success.
   */
  [[nodiscard]] std::optional<std::string> readUnicodeString(size_t maxOutputBytes,
                                                             bool* hadReplacement = nullptr);

private:
  std::span<const uint8_t> data_;
  size_t baseOffset_ = 0;
  size_t pos_ = 0;
};

}  // namespace donner::editor::psd_import
