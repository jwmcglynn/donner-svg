#include "donner/editor/psd_import/PsdReader.h"

#include <algorithm>
#include <bit>
#include <limits>

#include "donner/base/xml/XMLEscape.h"

namespace donner::editor::psd_import {

namespace {

void AppendUtf8(uint32_t codepoint, std::string* out) {
  if (codepoint <= 0x7FU) {
    out->push_back(static_cast<char>(codepoint));
  } else if (codepoint <= 0x7FFU) {
    out->push_back(static_cast<char>(0xC0U | (codepoint >> 6)));
    out->push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
  } else if (codepoint <= 0xFFFFU) {
    out->push_back(static_cast<char>(0xE0U | (codepoint >> 12)));
    out->push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
    out->push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
  } else {
    out->push_back(static_cast<char>(0xF0U | (codepoint >> 18)));
    out->push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3FU)));
    out->push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
    out->push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
  }
}

size_t Utf8Length(uint32_t codepoint) {
  if (codepoint <= 0x7FU) {
    return 1;
  }
  if (codepoint <= 0x7FFU) {
    return 2;
  }
  if (codepoint <= 0xFFFFU) {
    return 3;
  }
  return 4;
}

bool ReadContinuationByte(std::string_view input, size_t pos, uint8_t* outByte) {
  const auto byte = static_cast<uint8_t>(input[pos]);
  if ((byte & 0xC0U) != 0x80U) {
    return false;
  }
  *outByte = byte;
  return true;
}

bool DecodeUtf8TwoByte(std::string_view input, uint8_t b0, size_t* index, uint32_t* outCodepoint) {
  if (*index + 1 >= input.size()) {
    return false;
  }
  uint8_t b1 = 0;
  if (!ReadContinuationByte(input, *index + 1, &b1)) {
    return false;
  }
  const uint32_t cp = ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
  if (cp < 0x80U) {
    return false;
  }
  *outCodepoint = cp;
  *index += 2;
  return true;
}

bool DecodeUtf8ThreeByte(std::string_view input, uint8_t b0, size_t* index,
                         uint32_t* outCodepoint) {
  if (*index + 2 >= input.size()) {
    return false;
  }
  uint8_t b1 = 0;
  uint8_t b2 = 0;
  if (!ReadContinuationByte(input, *index + 1, &b1) ||
      !ReadContinuationByte(input, *index + 2, &b2)) {
    return false;
  }
  const uint32_t cp = ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
  const bool valid = cp >= 0x800U && (cp < 0xD800U || cp > 0xDFFFU);
  if (!valid) {
    return false;
  }
  *outCodepoint = cp;
  *index += 3;
  return true;
}

bool DecodeUtf8FourByte(std::string_view input, uint8_t b0, size_t* index, uint32_t* outCodepoint) {
  if (*index + 3 >= input.size()) {
    return false;
  }
  uint8_t b1 = 0;
  uint8_t b2 = 0;
  uint8_t b3 = 0;
  const bool ok = ReadContinuationByte(input, *index + 1, &b1) &&
                  ReadContinuationByte(input, *index + 2, &b2) &&
                  ReadContinuationByte(input, *index + 3, &b3);
  if (!ok) {
    return false;
  }
  const uint32_t cp =
      ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
  if (cp < 0x10000U || cp > 0x10FFFFU) {
    return false;
  }
  *outCodepoint = cp;
  *index += 4;
  return true;
}

bool DecodeNextUtf8(std::string_view input, size_t* index, uint32_t* outCodepoint) {
  const auto b0 = static_cast<uint8_t>(input[*index]);
  if (b0 < 0x80U) {
    *outCodepoint = b0;
    *index += 1;
    return true;
  }
  if ((b0 & 0xE0U) == 0xC0U && DecodeUtf8TwoByte(input, b0, index, outCodepoint)) {
    return true;
  }
  if ((b0 & 0xF0U) == 0xE0U && DecodeUtf8ThreeByte(input, b0, index, outCodepoint)) {
    return true;
  }
  if ((b0 & 0xF8U) == 0xF0U && DecodeUtf8FourByte(input, b0, index, outCodepoint)) {
    return true;
  }
  *index += 1;
  return false;
}

uint16_t ReadUtf16Unit(std::span<const uint8_t> bytes, size_t offset) {
  return (static_cast<uint16_t>(bytes[offset]) << 8) | static_cast<uint16_t>(bytes[offset + 1]);
}

uint32_t DecodeNextUtf16Codepoint(std::span<const uint8_t> bytes, size_t* index, bool* replaced) {
  const uint16_t unit = ReadUtf16Unit(bytes, *index);
  if (unit >= 0xD800U && unit <= 0xDBFFU) {
    if (*index + 3 < bytes.size()) {
      const uint16_t low = ReadUtf16Unit(bytes, *index + 2);
      if (low >= 0xDC00U && low <= 0xDFFFU) {
        *index += 2;
        return 0x10000U + (((static_cast<uint32_t>(unit) - 0xD800U) << 10) |
                           (static_cast<uint32_t>(low) - 0xDC00U));
      }
    }
    *replaced = true;
    return 0xFFFDU;
  }
  if (unit >= 0xDC00U && unit <= 0xDFFFU) {
    *replaced = true;
    return 0xFFFDU;
  }
  return unit;
}

bool NormalizeUtf16Codepoint(uint32_t* codepoint, bool isLast, bool* replaced) {
  if (*codepoint == 0) {
    // SPEC: Adobe PSD Unicode strings may append a trailing NUL code unit.
    if (isLast) {
      return false;
    }
    *codepoint = 0xFFFDU;
    *replaced = true;
    return true;
  }
  if (!xml::IsValidXmlCharacter(*codepoint)) {
    *codepoint = 0xFFFDU;
    *replaced = true;
  }
  return true;
}

}  // namespace

bool CheckedMultiply(uint64_t a, uint64_t b, uint64_t* out) {
  if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a) {
    return false;
  }
  *out = a * b;
  return true;
}

bool CheckedAdd(uint64_t a, uint64_t b, uint64_t* out) {
  if (b > std::numeric_limits<uint64_t>::max() - a) {
    return false;
  }
  *out = a + b;
  return true;
}

std::optional<std::string> DecodeUtf16BeToUtf8(std::span<const uint8_t> bytes,
                                               size_t maxOutputBytes, bool* hadReplacement) {
  if (bytes.size() % 2 != 0) {
    return std::nullopt;
  }

  std::string out;
  out.reserve(std::min(bytes.size(), maxOutputBytes));
  bool replaced = false;

  for (size_t i = 0; i < bytes.size(); i += 2) {
    uint32_t codepoint = DecodeNextUtf16Codepoint(bytes, &i, &replaced);
    if (!NormalizeUtf16Codepoint(&codepoint, i + 2 == bytes.size(), &replaced)) {
      break;
    }
    const size_t needed = Utf8Length(codepoint);
    if (needed > maxOutputBytes - out.size()) {
      return std::nullopt;
    }
    AppendUtf8(codepoint, &out);
  }

  if (hadReplacement != nullptr) {
    *hadReplacement = replaced;
  }
  return out;
}

std::string SanitizeForXml(std::string_view input, bool* hadReplacement) {
  std::string out;
  out.reserve(input.size());
  bool replaced = false;
  size_t i = 0;
  while (i < input.size()) {
    uint32_t cp = 0;
    if (!DecodeNextUtf8(input, &i, &cp) || !xml::IsValidXmlCharacter(cp)) {
      AppendUtf8(0xFFFDU, &out);
      replaced = true;
    } else {
      AppendUtf8(cp, &out);
    }
  }
  if (hadReplacement != nullptr) {
    *hadReplacement = replaced;
  }
  return out;
}

bool ByteReader::seek(size_t position) {
  if (position > data_.size()) {
    return false;
  }
  pos_ = position;
  return true;
}

bool ByteReader::skip(size_t count) {
  if (!hasRemaining(count)) {
    return false;
  }
  pos_ += count;
  return true;
}

std::optional<std::span<const uint8_t>> ByteReader::readBytes(size_t count) {
  if (!hasRemaining(count)) {
    return std::nullopt;
  }
  const std::span<const uint8_t> slice = data_.subspan(pos_, count);
  pos_ += count;
  return slice;
}

std::optional<ByteReader> ByteReader::readSlice(size_t count) {
  const size_t startOffset = absoluteOffset();
  const auto bytes = readBytes(count);
  if (!bytes) {
    return std::nullopt;
  }
  return ByteReader(*bytes, startOffset);
}

std::optional<uint8_t> ByteReader::readU8() {
  if (!hasRemaining(1)) {
    return std::nullopt;
  }
  return data_[pos_++];
}

std::optional<int8_t> ByteReader::readI8() {
  const auto value = readU8();
  if (!value) {
    return std::nullopt;
  }
  return static_cast<int8_t>(*value);
}

std::optional<uint16_t> ByteReader::readU16BE() {
  const auto bytes = readBytes(2);
  if (!bytes) {
    return std::nullopt;
  }
  return static_cast<uint16_t>((static_cast<uint16_t>((*bytes)[0]) << 8) |
                               static_cast<uint16_t>((*bytes)[1]));
}

std::optional<int16_t> ByteReader::readI16BE() {
  const auto value = readU16BE();
  if (!value) {
    return std::nullopt;
  }
  return static_cast<int16_t>(*value);
}

std::optional<uint32_t> ByteReader::readU32BE() {
  const auto bytes = readBytes(4);
  if (!bytes) {
    return std::nullopt;
  }
  return (static_cast<uint32_t>((*bytes)[0]) << 24) | (static_cast<uint32_t>((*bytes)[1]) << 16) |
         (static_cast<uint32_t>((*bytes)[2]) << 8) | static_cast<uint32_t>((*bytes)[3]);
}

std::optional<int32_t> ByteReader::readI32BE() {
  const auto value = readU32BE();
  if (!value) {
    return std::nullopt;
  }
  return static_cast<int32_t>(*value);
}

std::optional<uint64_t> ByteReader::readU64BE() {
  const auto bytes = readBytes(8);
  if (!bytes) {
    return std::nullopt;
  }
  uint64_t result = 0;
  for (uint8_t byte : *bytes) {
    result = (result << 8) | byte;
  }
  return result;
}

std::optional<double> ByteReader::readF64BE() {
  const auto bits = readU64BE();
  if (!bits) {
    return std::nullopt;
  }
  return std::bit_cast<double>(*bits);
}

std::optional<FourCC> ByteReader::readFourCC() {
  const auto bytes = readBytes(4);
  if (!bytes) {
    return std::nullopt;
  }
  return FourCC{{static_cast<char>((*bytes)[0]), static_cast<char>((*bytes)[1]),
                 static_cast<char>((*bytes)[2]), static_cast<char>((*bytes)[3])}};
}

std::optional<std::string> ByteReader::readPascalString(size_t padMultiple) {
  const auto length = readU8();
  if (!length) {
    return std::nullopt;
  }
  const auto bytes = readBytes(*length);
  if (!bytes) {
    return std::nullopt;
  }
  const size_t consumed = 1 + static_cast<size_t>(*length);
  if (padMultiple > 1) {
    const size_t remainder = consumed % padMultiple;
    if (remainder != 0 && !skip(padMultiple - remainder)) {
      return std::nullopt;
    }
  }
  return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

std::optional<std::string> ByteReader::readUnicodeString(size_t maxOutputBytes,
                                                         bool* hadReplacement) {
  const auto codeUnitCount = readU32BE();
  if (!codeUnitCount) {
    return std::nullopt;
  }
  uint64_t byteCount = 0;
  if (!CheckedMultiply(*codeUnitCount, 2, &byteCount) || byteCount > remaining()) {
    return std::nullopt;
  }
  const auto bytes = readBytes(static_cast<size_t>(byteCount));
  if (!bytes) {
    return std::nullopt;
  }
  return DecodeUtf16BeToUtf8(*bytes, maxOutputBytes, hadReplacement);
}

}  // namespace donner::editor::psd_import
