#include "donner/editor/psd_import/PsdDescriptor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

#include "donner/base/parser/NumberParser.h"

namespace donner::editor::psd_import {

namespace {

constexpr uint32_t kDescriptorVersion = 16;

uint8_t ClampUnitToU8(double v) {
  if (!std::isfinite(v)) {
    return 0;
  }
  return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
}

bool IsAsciiSpace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f';
}

bool IsEngineKeyChar(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
         ch == '_' || ch == '-';
}

bool IsNumberStart(char ch) {
  return (ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.';
}

PsdImportError DescError(PsdImportErrorCode code, size_t offset, std::string message) {
  return PsdImportError{code, offset, std::move(message)};
}

Expected<std::string, PsdImportError> ReadKeyOrClassId(ByteReader* reader, size_t maxBytes) {
  const auto length = reader->readU32BE();
  if (!length) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor key or class ID length"));
  }
  const size_t actualLength = (*length == 0) ? 4U : static_cast<size_t>(*length);
  if (actualLength > maxBytes) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Descriptor key or class ID exceeds string limit"));
  }
  const auto bytes = reader->readBytes(actualLength);
  if (!bytes) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor key or class ID"));
  }
  return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

Expected<std::string, PsdImportError> ReadBoundedUnicodeString(ByteReader* reader, size_t maxBytes,
                                                               bool* hadReplacement = nullptr) {
  const auto codeUnitCount = reader->readU32BE();
  if (!codeUnitCount) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor Unicode string length"));
  }
  uint64_t byteCount = 0;
  if (!CheckedMultiply(*codeUnitCount, 2, &byteCount)) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Descriptor Unicode string length overflow"));
  }
  if (byteCount > reader->remaining()) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Descriptor Unicode string extends past buffer"));
  }
  if (*codeUnitCount > maxBytes) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Descriptor Unicode string exceeds string limit"));
  }
  const auto bytes = reader->readBytes(static_cast<size_t>(byteCount));
  if (!bytes) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor Unicode string bytes"));
  }
  auto decoded = DecodeUtf16BeToUtf8(*bytes, maxBytes, hadReplacement);
  if (!decoded) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Decoded descriptor Unicode string exceeds string limit"));
  }
  return std::move(*decoded);
}

Expected<void, PsdImportError> SkipKeySequence(ByteReader* reader, size_t maxBytes, int count) {
  for (int i = 0; i < count; ++i) {
    if (auto k = ReadKeyOrClassId(reader, maxBytes); !k) {
      return Unexpected(std::move(k).error());
    }
  }
  return {};
}

Expected<void, PsdImportError> SkipKeyedReferenceEntry(ByteReader* reader, int keyCount,
                                                       bool trailingU32, size_t maxStringBytes) {
  if (auto s = ReadBoundedUnicodeString(reader, maxStringBytes); !s) {
    return Unexpected(std::move(s).error());
  }
  if (auto keys = SkipKeySequence(reader, maxStringBytes, keyCount); !keys) {
    return keys;
  }
  if (trailingU32 && !reader->readU32BE()) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Malformed descriptor offset reference"));
  }
  return {};
}

Expected<void, PsdImportError> SkipOneReferenceEntry(ByteReader* reader, FourCC refType,
                                                     size_t maxStringBytes) {
  if (refType == "Idnt" || refType == "indx") {
    return reader->readU32BE() ? Expected<void, PsdImportError>{}
                               : Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                                      reader->absoluteOffset(),
                                                      "Malformed descriptor identifier reference"));
  }
  if (refType == "name") {
    auto s = ReadBoundedUnicodeString(reader, maxStringBytes);
    return s ? Expected<void, PsdImportError>{} : Unexpected(std::move(s).error());
  }
  if (refType == "prop") {
    return SkipKeyedReferenceEntry(reader, 2, false, maxStringBytes);
  }
  if (refType == "Clss") {
    return SkipKeyedReferenceEntry(reader, 1, false, maxStringBytes);
  }
  if (refType == "Enmr") {
    return SkipKeyedReferenceEntry(reader, 3, false, maxStringBytes);
  }
  if (refType == "rele") {
    return SkipKeyedReferenceEntry(reader, 1, true, maxStringBytes);
  }
  return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                              "Unsupported descriptor reference type"));
}

Expected<void, PsdImportError> SkipReferenceItem(ByteReader* reader, const PsdImportLimits& limits,
                                                 PsdDescriptorBudget* budget) {
  const auto itemCount = reader->readU32BE();
  if (!itemCount) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor reference count"));
  }
  if (*itemCount > limits.maxDescriptorItems) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Descriptor reference count exceeds limit"));
  }
  for (uint32_t i = 0; i < *itemCount; ++i) {
    if (budget->totalItems >= limits.maxTotalDescriptorItems) {
      return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                  "Total descriptor item budget exceeded"));
    }
    ++budget->totalItems;
    const auto refType = reader->readFourCC();
    if (!refType) {
      return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                  reader->absoluteOffset(), "Truncated descriptor reference type"));
    }
    if (auto status = SkipOneReferenceEntry(reader, *refType, limits.maxStringBytes); !status) {
      return status;
    }
  }
  return {};
}

Expected<PsdDescriptorVariant, PsdImportError> ParseDescriptorValue(
    ByteReader* reader, FourCC osType, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    size_t depth, std::string_view key, std::string_view trackedStringKey,
    bool* trackedStringReplaced);

Expected<PsdDescriptorVariant, PsdImportError> ParseListValue(
    ByteReader* reader, const PsdImportLimits& limits, PsdDescriptorBudget* budget, size_t depth,
    std::string_view trackedStringKey, bool* trackedStringReplaced) {
  if (depth + 1 > limits.maxDescriptorDepth) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Action descriptor nesting depth exceeds limit"));
  }
  const auto listCount = reader->readU32BE();
  if (!listCount) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor list count"));
  }
  if (*listCount > limits.maxDescriptorItems) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Descriptor list count exceeds limit"));
  }
  auto list = std::make_unique<PsdDescriptorList>();
  list->items.reserve(std::min<size_t>(*listCount, 64));
  for (uint32_t i = 0; i < *listCount; ++i) {
    if (budget->totalItems >= limits.maxTotalDescriptorItems) {
      return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                  "Total descriptor item budget exceeded"));
    }
    ++budget->totalItems;
    const auto itemType = reader->readFourCC();
    if (!itemType) {
      return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                  reader->absoluteOffset(), "Truncated descriptor list item type"));
    }
    auto item = ParseDescriptorValue(reader, *itemType, limits, budget, depth + 1, {},
                                     trackedStringKey, trackedStringReplaced);
    if (!item) {
      return Unexpected(std::move(item).error());
    }
    list->items.push_back(std::move(*item));
  }
  return PsdDescriptorVariant(std::move(list));
}

Expected<PsdDescriptorVariant, PsdImportError> ParseRawDataValue(ByteReader* reader,
                                                                 const PsdImportLimits& limits,
                                                                 PsdDescriptorBudget* budget) {
  const auto byteLen = reader->readU32BE();
  if (!byteLen) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Truncated descriptor raw data length"));
  }
  uint64_t nextTotalRaw = 0;
  if (*byteLen > limits.maxRawDescriptorBytes ||
      !CheckedAdd(budget->totalRawBytes, *byteLen, &nextTotalRaw) ||
      nextTotalRaw > limits.maxTotalRawDescriptorBytes) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Descriptor raw data exceeds configured limit"));
  }
  const auto bytes = reader->readBytes(*byteLen);
  if (!bytes) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Descriptor raw data extends past buffer"));
  }
  budget->totalRawBytes = static_cast<size_t>(nextTotalRaw);
  return PsdDescriptorVariant(PsdRawData{std::vector<uint8_t>(bytes->begin(), bytes->end())});
}

Expected<PsdDescriptorVariant, PsdImportError> ParseIntOrBoolValue(ByteReader* reader,
                                                                   FourCC osType) {
  if (osType == "long") {
    const auto val = reader->readI32BE();
    return val ? Expected<PsdDescriptorVariant, PsdImportError>(*val)
               : Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                      reader->absoluteOffset(), "Truncated descriptor integer"));
  }
  if (osType == "comp") {
    const auto bits = reader->readU64BE();
    return bits ? Expected<PsdDescriptorVariant, PsdImportError>(static_cast<int64_t>(*bits))
                : Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor 64-bit integer"));
  }
  if (osType == "bool") {
    const auto val = reader->readU8();
    return val ? Expected<PsdDescriptorVariant, PsdImportError>(*val != 0)
               : Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                      reader->absoluteOffset(), "Truncated descriptor boolean"));
  }
  return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                              "Unsupported descriptor OSType: " + osType.str()));
}

Expected<PsdDescriptorVariant, PsdImportError> ParseScalarDescriptorValue(ByteReader* reader,
                                                                          FourCC osType) {
  if (osType == "doub") {
    const auto val = reader->readF64BE();
    return val ? Expected<PsdDescriptorVariant, PsdImportError>(*val)
               : Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                      reader->absoluteOffset(), "Truncated descriptor double"));
  }
  if (osType == "UntF") {
    const auto unit = reader->readFourCC();
    const auto val = reader->readF64BE();
    return (unit && val)
               ? Expected<PsdDescriptorVariant, PsdImportError>(PsdUnitFloat{*unit, *val})
               : Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection,
                                      reader->absoluteOffset(), "Truncated descriptor unit float"));
  }
  return ParseIntOrBoolValue(reader, osType);
}

Expected<PsdDescriptorVariant, PsdImportError> ParseEnumValue(ByteReader* reader,
                                                              const PsdImportLimits& limits) {
  auto typeId = ReadKeyOrClassId(reader, limits.maxStringBytes);
  auto valueId = typeId ? ReadKeyOrClassId(reader, limits.maxStringBytes) : std::move(typeId);
  if (!typeId || !valueId) {
    return Unexpected(std::move(valueId).error());
  }
  return PsdDescriptorVariant(PsdEnumValue{std::move(*typeId), std::move(*valueId)});
}

Expected<PsdDescriptorVariant, PsdImportError> ParseClassValue(ByteReader* reader,
                                                               const PsdImportLimits& limits) {
  auto name = ReadBoundedUnicodeString(reader, limits.maxStringBytes);
  auto classId = name ? ReadKeyOrClassId(reader, limits.maxStringBytes) : std::move(name);
  if (!name || !classId) {
    return Unexpected(std::move(classId).error());
  }
  return PsdDescriptorVariant(PsdClassValue{std::move(*name), std::move(*classId)});
}

Expected<PsdDescriptorVariant, PsdImportError> ParseStringOrPairValue(
    ByteReader* reader, FourCC osType, const PsdImportLimits& limits, std::string_view key,
    std::string_view trackedStringKey, bool* trackedStringReplaced) {
  if (osType == "TEXT") {
    bool* trackPtr =
        (!trackedStringKey.empty() && key == trackedStringKey) ? trackedStringReplaced : nullptr;
    auto str = ReadBoundedUnicodeString(reader, limits.maxStringBytes, trackPtr);
    return str ? Expected<PsdDescriptorVariant, PsdImportError>(std::move(*str))
               : Unexpected(std::move(str).error());
  }
  return osType == "enum" ? ParseEnumValue(reader, limits) : ParseClassValue(reader, limits);
}

bool IsStringOrPairType(FourCC osType) {
  return osType == "TEXT" || osType == "enum" || osType == "type" || osType == "GlbC";
}

bool IsRawDataType(FourCC osType) {
  return osType == "tdta" || osType == "alis" || osType == "Pth ";
}

Expected<PsdDescriptorVariant, PsdImportError> ParseDescriptorValue(
    ByteReader* reader, FourCC osType, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    size_t depth, std::string_view key, std::string_view trackedStringKey,
    bool* trackedStringReplaced) {
  if (osType == "Objc" || osType == "GlbO") {
    auto nested = ParseActionDescriptor(reader, limits, budget, depth + 1, trackedStringKey,
                                        trackedStringReplaced);
    return nested ? Expected<PsdDescriptorVariant, PsdImportError>(
                        std::make_unique<PsdDescriptor>(std::move(*nested)))
                  : Unexpected(std::move(nested).error());
  }
  if (osType == "VlLs") {
    return ParseListValue(reader, limits, budget, depth, trackedStringKey, trackedStringReplaced);
  }
  if (IsStringOrPairType(osType)) {
    return ParseStringOrPairValue(reader, osType, limits, key, trackedStringKey,
                                  trackedStringReplaced);
  }
  if (IsRawDataType(osType)) {
    return ParseRawDataValue(reader, limits, budget);
  }
  if (osType == "obj ") {
    auto skipped = SkipReferenceItem(reader, limits, budget);
    return skipped ? Expected<PsdDescriptorVariant, PsdImportError>(PsdRawData{})
                   : Unexpected(std::move(skipped).error());
  }
  return ParseScalarDescriptorValue(reader, osType);
}

PsdRgba8 HsbToSrgb(double hDegrees, double sPercent, double bPercent) {
  const double h = std::fmod(std::fmod(hDegrees, 360.0) + 360.0, 360.0) / 60.0;
  const double s = std::clamp(sPercent / 100.0, 0.0, 1.0);
  const double v = std::clamp(bPercent / 100.0, 0.0, 1.0);
  const double c = v * s;
  const double x = c * (1.0 - std::abs(std::fmod(h, 2.0) - 1.0));
  const double m = v - c;
  static constexpr std::array<std::array<double, 3>, 6> kSectors = {{
      {1, 2, 0},
      {2, 1, 0},
      {0, 1, 2},
      {0, 2, 1},
      {2, 0, 1},
      {1, 0, 2},
  }};
  const size_t sector = std::min<size_t>(static_cast<size_t>(h), 5);
  const std::array<double, 3> vals = {0.0, c, x};
  const auto& map = kSectors[sector];
  return PsdRgba8{ClampUnitToU8(vals[static_cast<size_t>(map[0])] + m),
                  ClampUnitToU8(vals[static_cast<size_t>(map[1])] + m),
                  ClampUnitToU8(vals[static_cast<size_t>(map[2])] + m), 255};
}

void AdvanceEngineParen(std::string_view text, size_t* index, bool* inParen) {
  if (text[*index] == '\\' && *index + 1 < text.size()) {
    ++(*index);
  } else if (text[*index] == ')') {
    *inParen = false;
  }
}

size_t FindEngineKey(std::string_view text, std::string_view key, size_t start = 0) {
  bool inParen = false;
  for (size_t i = start; i < text.size(); ++i) {
    if (inParen) {
      AdvanceEngineParen(text, &i, &inParen);
      continue;
    }
    if (text[i] == '(') {
      inParen = true;
      continue;
    }
    if (text[i] == key.front() && text.substr(i, key.size()) == key) {
      const size_t after = i + key.size();
      if (after >= text.size() || !IsEngineKeyChar(text[after])) {
        return i;
      }
    }
  }
  return std::string_view::npos;
}

bool IsEngineNumberDelimiter(char ch) {
  return IsAsciiSpace(ch) || ch == ']' || ch == '>' || ch == '/';
}

std::optional<double> ParseEngineNumberAt(std::string_view text, size_t* inOutIndex) {
  size_t i = *inOutIndex;
  while (i < text.size() && IsAsciiSpace(text[i])) {
    ++i;
  }
  if (i >= text.size() || !IsNumberStart(text[i])) {
    return std::nullopt;
  }
  auto parsed = parser::NumberParser::Parse(text.substr(i, std::min<size_t>(48, text.size() - i)));
  if (!parsed.hasResult() || !std::isfinite(parsed.result().number)) {
    return std::nullopt;
  }
  const size_t end = i + parsed.result().consumedChars;
  if (end < text.size() && !IsEngineNumberDelimiter(text[end])) {
    return std::nullopt;
  }
  *inOutIndex = end;
  return parsed.result().number;
}

std::optional<double> ParseAsciiDoubleAfter(std::string_view text, std::string_view key) {
  const size_t pos = FindEngineKey(text, key);
  if (pos == std::string_view::npos) {
    return std::nullopt;
  }
  size_t i = pos + key.size();
  return ParseEngineNumberAt(text, &i);
}

bool MatchesDigraph(std::string_view text, size_t pos, char ch) {
  return text[pos] == ch && pos + 1 < text.size() && text[pos + 1] == ch;
}

std::optional<std::string_view> SliceEngineDict(std::string_view text, size_t startAfterOpen) {
  size_t depth = 1;
  bool inParen = false;
  for (size_t i = startAfterOpen; i < text.size(); ++i) {
    if (inParen) {
      AdvanceEngineParen(text, &i, &inParen);
      continue;
    }
    if (text[i] == '(') {
      inParen = true;
    } else if (MatchesDigraph(text, i, '<')) {
      ++depth;
      ++i;
    } else if (MatchesDigraph(text, i, '>')) {
      if (--depth == 0) {
        return text.substr(startAfterOpen, i - startAfterOpen);
      }
      ++i;
    }
  }
  return std::nullopt;
}

std::optional<std::string_view> FindBracketArrayAfterKey(std::string_view dict,
                                                         std::string_view key) {
  const size_t keyPos = FindEngineKey(dict, key);
  if (keyPos == std::string_view::npos) {
    return std::nullopt;
  }
  const size_t openBracket = dict.find('[', keyPos);
  const size_t closeBracket = dict.find(']', keyPos);
  if (openBracket == std::string_view::npos || closeBracket == std::string_view::npos ||
      closeBracket <= openBracket) {
    return std::nullopt;
  }
  return dict.substr(openBracket + 1, closeBracket - openBracket - 1);
}

std::optional<PsdRgba8> ConvertEngineFillValues(int32_t type, std::span<const double> values) {
  if (type == 0 && values.size() == 2) {
    const uint8_t gray = ClampUnitToU8(values[1]);
    return PsdRgba8{gray, gray, gray, ClampUnitToU8(values[0])};
  }
  if (type == 1 && values.size() == 4) {
    return PsdRgba8{ClampUnitToU8(values[1]), ClampUnitToU8(values[2]), ClampUnitToU8(values[3]),
                    ClampUnitToU8(values[0])};
  }
  if (type == 2 && values.size() == 5) {
    // SPEC: EngineData CMYK stores [A, C, M, Y, K] ink fractions in [0, 1].
    const double k = std::clamp(values[4], 0.0, 1.0);
    const double r = (1.0 - std::clamp(values[1], 0.0, 1.0)) * (1.0 - k);
    const double g = (1.0 - std::clamp(values[2], 0.0, 1.0)) * (1.0 - k);
    const double b = (1.0 - std::clamp(values[3], 0.0, 1.0)) * (1.0 - k);
    return PsdRgba8{ClampUnitToU8(r), ClampUnitToU8(g), ClampUnitToU8(b), ClampUnitToU8(values[0])};
  }
  return std::nullopt;
}

std::optional<PsdRgba8> ParseEngineDataFillColor(std::string_view text) {
  const size_t fillPos = FindEngineKey(text, "/FillColor");
  if (fillPos == std::string_view::npos) {
    return std::nullopt;
  }
  size_t cursor = fillPos + std::string_view("/FillColor").size();
  while (cursor < text.size() && IsAsciiSpace(text[cursor])) {
    ++cursor;
  }
  const auto dict = (cursor + 1 < text.size() && MatchesDigraph(text, cursor, '<'))
                        ? SliceEngineDict(text, cursor + 2)
                        : std::nullopt;
  const auto list = dict ? FindBracketArrayAfterKey(*dict, "/Values") : std::nullopt;
  if (!dict || !list) {
    return std::nullopt;
  }
  const int32_t colorType =
      static_cast<int32_t>(ParseAsciiDoubleAfter(*dict, "/Type").value_or(1.0));
  std::vector<double> values;
  size_t i = 0;
  while (values.size() < 6) {
    const auto val = ParseEngineNumberAt(*list, &i);
    if (!val) {
      break;
    }
    values.push_back(*val);
  }
  return ConvertEngineFillValues(colorType, values);
}

char DecodeEngineEscape(std::string_view slice, size_t* index) {
  const char next = slice[*index + 1];
  if (next < '0' || next > '7') {
    ++(*index);
    return next;
  }
  uint32_t oct = 0;
  size_t consumed = 0;
  while (consumed < 3 && *index + 1 + consumed < slice.size()) {
    const char d = slice[*index + 1 + consumed];
    if (d < '0' || d > '7') {
      break;
    }
    oct = (oct << 3) | static_cast<uint32_t>(d - '0');
    ++consumed;
  }
  *index += consumed;
  return static_cast<char>(oct & 0xFFU);
}

std::optional<std::string> DecodeEngineFontString(std::string raw, size_t maxStringBytes) {
  // SPEC: PostScript/EngineData strings prefix UTF-16BE with a 0xFE 0xFF BOM.
  if (raw.size() >= 2 && static_cast<uint8_t>(raw[0]) == 0xFEU &&
      static_cast<uint8_t>(raw[1]) == 0xFFU) {
    const size_t payloadSize = (raw.size() - 2) & ~size_t{1};
    const std::span<const uint8_t> utf16(reinterpret_cast<const uint8_t*>(raw.data() + 2),
                                         payloadSize);
    return DecodeUtf16BeToUtf8(utf16, std::min<size_t>(256, maxStringBytes));
  }
  return raw.empty() ? std::nullopt : std::optional<std::string>(SanitizeForXml(raw));
}

std::optional<size_t> ParseSelectedFontIndex(std::string_view text) {
  const size_t styleRunPos = FindEngineKey(text, "/StyleRun");
  if (styleRunPos != std::string_view::npos) {
    const std::string_view runSlice =
        text.substr(styleRunPos, std::min<size_t>(2048, text.size() - styleRunPos));
    if (const auto idx = ParseAsciiDoubleAfter(runSlice, "/Font"); idx && *idx >= 0.0) {
      return static_cast<size_t>(std::llround(*idx));
    }
  }
  const size_t normalPos = FindEngineKey(text, "/StyleSheetSet");
  if (normalPos != std::string_view::npos) {
    const std::string_view sheetSlice =
        text.substr(normalPos, std::min<size_t>(2048, text.size() - normalPos));
    if (const auto idx = ParseAsciiDoubleAfter(sheetSlice, "/Font"); idx && *idx >= 0.0) {
      return static_cast<size_t>(std::llround(*idx));
    }
  }
  return 0;
}

std::string ReadEngineParenStringAt(std::string_view slice, size_t openParen) {
  std::string raw;
  for (size_t i = openParen + 1; i < slice.size() && raw.size() < 512; ++i) {
    if (slice[i] == '\\' && i + 1 < slice.size()) {
      raw.push_back(DecodeEngineEscape(slice, &i));
      continue;
    }
    if (slice[i] == ')') {
      break;
    }
    raw.push_back(slice[i]);
  }
  return raw;
}

std::optional<std::string> ParseEngineDataFontName(std::string_view text, size_t maxStringBytes) {
  const size_t fontSetPos = FindEngineKey(text, "/FontSet");
  if (fontSetPos == std::string_view::npos) {
    return std::nullopt;
  }
  const size_t targetIndex = ParseSelectedFontIndex(text).value_or(0);
  const std::string_view slice =
      text.substr(fontSetPos, std::min<size_t>(8192, text.size() - fontSetPos));
  size_t searchPos = 0;
  size_t currentIndex = 0;
  while (searchPos < slice.size()) {
    const size_t namePos = FindEngineKey(slice.substr(searchPos), "/Name");
    if (namePos == std::string_view::npos) {
      return std::nullopt;
    }
    const size_t absNamePos = searchPos + namePos;
    const size_t openParen = slice.find('(', absNamePos);
    if (openParen == std::string_view::npos) {
      return std::nullopt;
    }
    if (currentIndex == targetIndex) {
      return DecodeEngineFontString(ReadEngineParenStringAt(slice, openParen), maxStringBytes);
    }
    ++currentIndex;
    searchPos = openParen + 1;
  }
  return std::nullopt;
}

PsdRgba8 LerpColor(PsdRgba8 a, PsdRgba8 b, double t) {
  const double u = std::clamp(t, 0.0, 1.0);
  auto lerpCh = [u](uint8_t c0, uint8_t c1) -> uint8_t {
    return static_cast<uint8_t>(
        std::lround(static_cast<double>(c0) + u * (static_cast<double>(c1) - c0)));
  };
  return PsdRgba8{lerpCh(a.r, b.r), lerpCh(a.g, b.g), lerpCh(a.b, b.b), 255};
}

struct RawColorStop {
  double offset = 0.0;
  PsdRgba8 color{0, 0, 0, 255};
  double midpoint = 0.5;
};

struct RawOpacityStop {
  double offset = 0.0;
  uint8_t alpha = 255;
  double midpoint = 0.5;
};

double ReadStopMidpoint(const PsdDescriptor& desc) {
  return std::clamp(desc.findNumber("Mdpn").value_or(50.0) / 100.0, 0.05, 0.95);
}

double EvalMidpointWeight(double t, double midpointFrac) {
  const double u = std::clamp(t, 0.0, 1.0);
  if (std::abs(midpointFrac - 0.5) < 1e-4) {
    return u;
  }
  const double exponent = std::log(0.5) / std::log(std::clamp(midpointFrac, 0.05, 0.95));
  return std::pow(u, exponent);
}

std::vector<RawColorStop> ExtractGradientColorStops(const PsdDescriptor& gradDesc,
                                                    size_t maxStops) {
  std::vector<RawColorStop> stops;
  const auto* colorList = gradDesc.findList("Clrs");
  if (colorList == nullptr) {
    return stops;
  }
  for (const auto& item : colorList->items) {
    if (stops.size() >= maxStops) {
      break;
    }
    const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&item);
    if (ptr == nullptr || *ptr == nullptr) {
      continue;
    }
    const double loc =
        std::clamp(static_cast<double>((*ptr)->findLong("Lctn").value_or(0)) / 4096.0, 0.0, 1.0);
    const auto* clrDesc = (*ptr)->findDescriptor("Clr ");
    const PsdRgba8 color = clrDesc ? ParseColorDescriptor(*clrDesc).value_or(PsdRgba8{0, 0, 0, 255})
                                   : PsdRgba8{0, 0, 0, 255};
    stops.push_back(RawColorStop{loc, color, ReadStopMidpoint(**ptr)});
  }
  std::stable_sort(stops.begin(), stops.end(), [](const RawColorStop& a, const RawColorStop& b) {
    return a.offset < b.offset;
  });
  return stops;
}

std::vector<RawOpacityStop> ExtractGradientOpacityStops(const PsdDescriptor& gradDesc,
                                                        size_t maxStops) {
  std::vector<RawOpacityStop> stops;
  const auto* trnsList = gradDesc.findList("Trns");
  if (trnsList == nullptr) {
    return stops;
  }
  for (const auto& item : trnsList->items) {
    if (stops.size() >= maxStops) {
      break;
    }
    const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&item);
    if (ptr == nullptr || *ptr == nullptr) {
      continue;
    }
    const double loc =
        std::clamp(static_cast<double>((*ptr)->findLong("Lctn").value_or(0)) / 4096.0, 0.0, 1.0);
    const double op = std::clamp((*ptr)->findNumber("Opct").value_or(100.0) / 100.0, 0.0, 1.0);
    stops.push_back(RawOpacityStop{loc, ClampUnitToU8(op), ReadStopMidpoint(**ptr)});
  }
  std::stable_sort(
      stops.begin(), stops.end(),
      [](const RawOpacityStop& a, const RawOpacityStop& b) { return a.offset < b.offset; });
  return stops;
}

uint8_t SampleGradientOpacity(std::span<const RawOpacityStop> opacityStops, double offset) {
  if (opacityStops.empty()) {
    return 255;
  }
  if (offset <= opacityStops.front().offset) {
    return opacityStops.front().alpha;
  }
  for (size_t i = 1; i < opacityStops.size(); ++i) {
    if (offset <= opacityStops[i].offset) {
      const double span = opacityStops[i].offset - opacityStops[i - 1].offset;
      if (span <= 0.0) {
        return opacityStops[i].alpha;
      }
      const double t = EvalMidpointWeight((offset - opacityStops[i - 1].offset) / span,
                                          opacityStops[i - 1].midpoint);
      const double a = opacityStops[i - 1].alpha +
                       t * (static_cast<double>(opacityStops[i].alpha) - opacityStops[i - 1].alpha);
      return static_cast<uint8_t>(std::lround(std::clamp(a, 0.0, 255.0)));
    }
  }
  return opacityStops.back().alpha;
}

PsdRgba8 SampleGradientColorStop(std::span<const RawColorStop> colorStops, double offset) {
  if (offset <= colorStops.front().offset) {
    return colorStops.front().color;
  }
  for (size_t i = 1; i < colorStops.size(); ++i) {
    if (offset <= colorStops[i].offset) {
      const double span = colorStops[i].offset - colorStops[i - 1].offset;
      return span <= 0.0 ? colorStops[i].color
                         : LerpColor(colorStops[i - 1].color, colorStops[i].color,
                                     EvalMidpointWeight((offset - colorStops[i - 1].offset) / span,
                                                        colorStops[i - 1].midpoint));
    }
  }
  return colorStops.back().color;
}

void InsertMidpointSamples(std::span<const RawColorStop> colorStops,
                           std::span<const RawOpacityStop> opacityStops, size_t stopBudget,
                           std::vector<PsdGradientStop>* merged) {
  const bool hasColorMdpn =
      std::any_of(colorStops.begin(), colorStops.end(),
                  [](const RawColorStop& s) { return std::abs(s.midpoint - 0.5) >= 1e-4; });
  const bool hasOpacityMdpn =
      std::any_of(opacityStops.begin(), opacityStops.end(),
                  [](const RawOpacityStop& s) { return std::abs(s.midpoint - 0.5) >= 1e-4; });
  if (!hasColorMdpn && !hasOpacityMdpn) {
    return;
  }
  const std::vector<PsdGradientStop> base = *merged;
  for (size_t i = 1; i < base.size() && merged->size() < stopBudget; ++i) {
    const double span = base[i].offset - base[i - 1].offset;
    if (span <= 1e-6) {
      continue;
    }
    for (double frac : {0.25, 0.5, 0.75}) {
      if (merged->size() >= stopBudget) {
        break;
      }
      const double off = base[i - 1].offset + span * frac;
      PsdRgba8 color = SampleGradientColorStop(colorStops, off);
      color.a = SampleGradientOpacity(opacityStops, off);
      merged->push_back(PsdGradientStop{off, color});
    }
  }
}

std::pair<size_t, size_t> FindMatchingOpacityRange(std::span<const RawOpacityStop> opacityStops,
                                                   double offset) {
  size_t oStart = opacityStops.size();
  size_t oEnd = 0;
  for (size_t oi = 0; oi < opacityStops.size(); ++oi) {
    if (std::abs(opacityStops[oi].offset - offset) < 1e-6) {
      oStart = std::min(oStart, oi);
      oEnd = oi + 1;
    }
  }
  return {oStart, oEnd};
}

void AppendOffsetGroupStops(std::span<const RawColorStop> colorStops, size_t cStart, size_t cEnd,
                            std::span<const RawOpacityStop> opacityStops, size_t oStart,
                            size_t oEnd, size_t stopBudget, std::vector<PsdGradientStop>* merged) {
  const size_t cCount = cEnd - cStart;
  const size_t oCount = oEnd - oStart;
  const size_t emitCount = std::max(cCount, oCount);
  for (size_t k = 0; k < emitCount && merged->size() < stopBudget; ++k) {
    const auto& cs = colorStops[cStart + std::min(k, cCount - 1)];
    PsdRgba8 color = cs.color;
    color.a = opacityStops[oStart + std::min(k, oCount - 1)].alpha;
    merged->push_back(PsdGradientStop{cs.offset, color});
  }
}

void AppendColorStopGroups(std::span<const RawColorStop> colorStops,
                           std::span<const RawOpacityStop> opacityStops, size_t stopBudget,
                           std::vector<PsdGradientStop>* merged) {
  size_t ci = 0;
  while (ci < colorStops.size() && merged->size() < stopBudget) {
    size_t cEnd = ci + 1;
    while (cEnd < colorStops.size() &&
           std::abs(colorStops[cEnd].offset - colorStops[ci].offset) < 1e-6) {
      ++cEnd;
    }
    const auto [oStart, oEnd] = FindMatchingOpacityRange(opacityStops, colorStops[ci].offset);
    if (oStart < oEnd) {
      AppendOffsetGroupStops(colorStops, ci, cEnd, opacityStops, oStart, oEnd, stopBudget, merged);
    } else {
      for (size_t k = ci; k < cEnd && merged->size() < stopBudget; ++k) {
        PsdRgba8 color = colorStops[k].color;
        color.a = SampleGradientOpacity(opacityStops, colorStops[k].offset);
        merged->push_back(PsdGradientStop{colorStops[k].offset, color});
      }
    }
    ci = cEnd;
  }
}

void AppendUnmatchedOpacityStops(std::span<const RawColorStop> colorStops,
                                 std::span<const RawOpacityStop> opacityStops, size_t stopBudget,
                                 std::vector<PsdGradientStop>* merged) {
  for (const auto& os : opacityStops) {
    if (merged->size() >= stopBudget) {
      break;
    }
    const bool matchesColor = std::any_of(
        colorStops.begin(), colorStops.end(),
        [&os](const RawColorStop& cs) { return std::abs(cs.offset - os.offset) < 1e-6; });
    if (!matchesColor) {
      PsdRgba8 color = SampleGradientColorStop(colorStops, os.offset);
      color.a = os.alpha;
      merged->push_back(PsdGradientStop{os.offset, color});
    }
  }
}

std::vector<PsdGradientStop> MergeGradientStops(std::span<const RawColorStop> colorStops,
                                                std::span<const RawOpacityStop> opacityStops,
                                                size_t maxStops, bool reverse) {
  std::vector<PsdGradientStop> merged;
  const size_t stopBudget = std::min<size_t>(std::max<size_t>(maxStops, 1) * 4, 256);
  AppendColorStopGroups(colorStops, opacityStops, stopBudget, &merged);
  AppendUnmatchedOpacityStops(colorStops, opacityStops, stopBudget, &merged);
  std::stable_sort(
      merged.begin(), merged.end(),
      [](const PsdGradientStop& a, const PsdGradientStop& b) { return a.offset < b.offset; });
  InsertMidpointSamples(colorStops, opacityStops, stopBudget, &merged);
  std::stable_sort(
      merged.begin(), merged.end(),
      [](const PsdGradientStop& a, const PsdGradientStop& b) { return a.offset < b.offset; });
  if (reverse) {
    for (auto& stop : merged) {
      stop.offset = 1.0 - stop.offset;
    }
    std::reverse(merged.begin(), merged.end());
  }
  return merged;
}

double ResolveStrokeLineWidth(const PsdDescriptor& desc, double dpiX) {
  double strokeDpi = desc.findNumber("strokeStyleResolution").value_or(dpiX);
  if (!std::isfinite(strokeDpi) || strokeDpi <= 0.0) {
    strokeDpi = dpiX;
  }
  if (const auto widthUf = desc.findUnitFloat("strokeStyleLineWidth")) {
    const double scaled =
        (widthUf->unit == "#Pnt") ? widthUf->value * (strokeDpi / 72.0) : widthUf->value;
    return std::max(0.0, scaled);
  }
  return std::max(0.0, desc.findNumber("strokeStyleLineWidth").value_or(1.0));
}

void ParseStrokeCapJoin(const PsdDescriptor& desc, PsdVectorStroke* stroke) {
  if (const auto* cap = desc.findEnum("strokeStyleLineCapType")) {
    if (cap->valueId == "strokeStyleRoundCap") {
      stroke->lineCap = PsdVectorStroke::LineCap::Round;
    } else if (cap->valueId == "strokeStyleSquareCap") {
      stroke->lineCap = PsdVectorStroke::LineCap::Square;
    }
  }
  if (const auto* join = desc.findEnum("strokeStyleLineJoinType")) {
    if (join->valueId == "strokeStyleRoundJoin") {
      stroke->lineJoin = PsdVectorStroke::LineJoin::Round;
    } else if (join->valueId == "strokeStyleBevelJoin") {
      stroke->lineJoin = PsdVectorStroke::LineJoin::Bevel;
    }
  }
}

void ParseStrokeDashArray(const PsdDescriptor& desc, PsdVectorStroke* stroke) {
  const auto* dashList = desc.findList("strokeStyleLineDashSet");
  if (dashList == nullptr) {
    return;
  }
  for (const auto& item : dashList->items) {
    if (stroke->dashArray.size() >= 64) {
      break;
    }
    double dashVal = -1.0;
    if (const auto* uf = std::get_if<PsdUnitFloat>(&item)) {
      // SPEC: Photoshop stores #Nne vector stroke dash values as multiples of stroke line width.
      dashVal = (uf->unit == "#Nne") ? uf->value * stroke->lineWidth : uf->value;
    } else if (const auto* d = std::get_if<double>(&item)) {
      dashVal = *d;
    }
    if (std::isfinite(dashVal) && dashVal >= 0.0) {
      stroke->dashArray.push_back(dashVal);
    }
  }
}

bool HasNonIdentityOriginTransform(const PsdDescriptor& item) {
  const auto* trnf = item.findDescriptor("Trnf");
  if (trnf == nullptr) {
    return false;
  }
  const double xx = trnf->findNumber("xx  ").value_or(1.0);
  const double xy = trnf->findNumber("xy  ").value_or(0.0);
  const double yx = trnf->findNumber("yx  ").value_or(0.0);
  const double yy = trnf->findNumber("yy  ").value_or(1.0);
  const double tx = trnf->findNumber("tx  ").value_or(0.0);
  const double ty = trnf->findNumber("ty  ").value_or(0.0);
  const bool linearIdentity = std::abs(xx - 1.0) <= 1e-4 && std::abs(xy) <= 1e-4 &&
                              std::abs(yx) <= 1e-4 && std::abs(yy - 1.0) <= 1e-4;
  return !linearIdentity || std::abs(tx) > 1e-4 || std::abs(ty) > 1e-4;
}

bool CornerMatches(const PsdDescriptor& corners, std::string_view key, double expectedX,
                   double expectedY) {
  const auto* corner = corners.findDescriptor(key);
  if (corner == nullptr) {
    return false;
  }
  const auto x = corner->findNumber("Hrzn");
  const auto y = corner->findNumber("Vrtc");
  return x && y && std::abs(*x - expectedX) <= 1e-2 && std::abs(*y - expectedY) <= 1e-2;
}

bool HasTransformedBoxCorners(const PsdDescriptor& item, const PsdOriginShape& shape) {
  const auto* corners = item.findDescriptor("keyOriginBoxCorners");
  if (corners == nullptr) {
    return false;
  }
  return !(CornerMatches(*corners, "rectangleCornerA", shape.left, shape.top) &&
           CornerMatches(*corners, "rectangleCornerB", shape.right, shape.top) &&
           CornerMatches(*corners, "rectangleCornerC", shape.right, shape.bottom) &&
           CornerMatches(*corners, "rectangleCornerD", shape.left, shape.bottom));
}

bool ReadFiniteTyShTransform(ByteReader* reader, PsdTextData* result) {
  const auto xx = reader->readF64BE();
  const auto xy = reader->readF64BE();
  const auto yx = reader->readF64BE();
  const auto yy = reader->readF64BE();
  const auto tx = reader->readF64BE();
  const auto ty = reader->readF64BE();
  const auto textVersion = reader->readU16BE();
  if (!xx || !xy || !yx || !yy || !tx || !ty || !textVersion || *textVersion != 50) {
    return false;
  }
  const std::array<double, 6> vals = {*xx, *xy, *yx, *yy, *tx, *ty};
  if (std::any_of(vals.begin(), vals.end(), [](double v) { return !std::isfinite(v); })) {
    return false;
  }
  result->xx = *xx;
  result->xy = *xy;
  result->yx = *yx;
  result->yy = *yy;
  result->tx = *tx;
  result->ty = *ty;
  return true;
}

}  // namespace

const PsdDescriptorVariant* PsdDescriptor::find(std::string_view key) const UTILS_LIFETIME_BOUND {
  for (const auto& entry : entries) {
    if (entry.key == key) {
      return &entry.value;
    }
  }
  return nullptr;
}

std::optional<double> PsdDescriptor::findNumber(std::string_view key) const {
  const auto* v = find(key);
  if (v == nullptr) {
    return std::nullopt;
  }
  if (const auto* d = std::get_if<double>(v)) {
    return std::isfinite(*d) ? std::optional<double>(*d) : std::nullopt;
  }
  if (const auto* uf = std::get_if<PsdUnitFloat>(v)) {
    return std::isfinite(uf->value) ? std::optional<double>(uf->value) : std::nullopt;
  }
  if (const auto* i = std::get_if<int32_t>(v)) {
    return static_cast<double>(*i);
  }
  return std::nullopt;
}

std::optional<PsdUnitFloat> PsdDescriptor::findUnitFloat(std::string_view key) const {
  const auto* v = find(key);
  if (v == nullptr) {
    return std::nullopt;
  }
  if (const auto* uf = std::get_if<PsdUnitFloat>(v)) {
    return std::isfinite(uf->value) ? std::optional<PsdUnitFloat>(*uf) : std::nullopt;
  }
  return std::nullopt;
}

std::optional<bool> PsdDescriptor::findBool(std::string_view key) const {
  const auto* v = find(key);
  if (v == nullptr) {
    return std::nullopt;
  }
  if (const auto* b = std::get_if<bool>(v)) {
    return *b;
  }
  return std::nullopt;
}

std::optional<int32_t> PsdDescriptor::findLong(std::string_view key) const {
  const auto* v = find(key);
  if (v == nullptr) {
    return std::nullopt;
  }
  if (const auto* i = std::get_if<int32_t>(v)) {
    return *i;
  }
  return std::nullopt;
}

const PsdEnumValue* PsdDescriptor::findEnum(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  return v != nullptr ? std::get_if<PsdEnumValue>(v) : nullptr;
}

const std::string* PsdDescriptor::findString(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  return v != nullptr ? std::get_if<std::string>(v) : nullptr;
}

const PsdDescriptor* PsdDescriptor::findDescriptor(std::string_view key) const
    UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  if (v == nullptr) {
    return nullptr;
  }
  const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(v);
  return ptr != nullptr ? ptr->get() : nullptr;
}

const PsdDescriptorList* PsdDescriptor::findList(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  if (v == nullptr) {
    return nullptr;
  }
  const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptorList>>(v);
  return ptr != nullptr ? ptr->get() : nullptr;
}

const PsdRawData* PsdDescriptor::findRawData(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  return v != nullptr ? std::get_if<PsdRawData>(v) : nullptr;
}

PsdRgba8 CmykToSrgb(double c, double m, double y, double k, uint8_t alpha) {
  const double cc = std::clamp(c, 0.0, 1.0);
  const double mm = std::clamp(m, 0.0, 1.0);
  const double yy = std::clamp(y, 0.0, 1.0);
  const double kk = std::clamp(k, 0.0, 1.0);
  return PsdRgba8{ClampUnitToU8((1.0 - cc) * (1.0 - kk)), ClampUnitToU8((1.0 - mm) * (1.0 - kk)),
                  ClampUnitToU8((1.0 - yy) * (1.0 - kk)), alpha};
}

namespace {

Expected<PsdDescriptorEntry, PsdImportError> ParseOneDescriptorEntry(
    ByteReader* reader, const PsdImportLimits& limits, PsdDescriptorBudget* budget, size_t depth,
    std::string_view trackedStringKey, bool* trackedStringReplaced) {
  if (budget->totalItems >= limits.maxTotalDescriptorItems) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Total descriptor item budget exceeded"));
  }
  ++budget->totalItems;
  auto key = ReadKeyOrClassId(reader, limits.maxStringBytes);
  const auto osType = key ? reader->readFourCC() : std::nullopt;
  if (!key || !osType) {
    return Unexpected(key ? DescError(PsdImportErrorCode::MalformedLayerSection,
                                      reader->absoluteOffset(), "Truncated descriptor entry type")
                          : std::move(key).error());
  }
  auto value = ParseDescriptorValue(reader, *osType, limits, budget, depth, *key, trackedStringKey,
                                    trackedStringReplaced);
  if (!value) {
    return Unexpected(std::move(value).error());
  }
  return PsdDescriptorEntry{std::move(*key), std::move(*value)};
}

}  // namespace

Expected<PsdDescriptor, PsdImportError> ParseActionDescriptor(
    ByteReader* reader, const PsdImportLimits& limits, PsdDescriptorBudget* budget, size_t depth,
    std::string_view trackedStringKey, bool* trackedStringReplaced) {
  if (depth > limits.maxDescriptorDepth) {
    return Unexpected(DescError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                "Action descriptor nesting depth exceeds limit"));
  }
  PsdDescriptor desc;
  auto name = ReadBoundedUnicodeString(reader, limits.maxStringBytes);
  auto classId = name ? ReadKeyOrClassId(reader, limits.maxStringBytes) : std::move(name);
  if (!name || !classId) {
    return Unexpected(std::move(classId).error());
  }
  const auto itemCount = reader->readU32BE();
  if (!itemCount || *itemCount > limits.maxDescriptorItems) {
    return Unexpected(DescError(
        itemCount ? PsdImportErrorCode::LimitExceeded : PsdImportErrorCode::MalformedLayerSection,
        reader->absoluteOffset(), "Invalid or oversized action descriptor item count"));
  }
  desc.name = std::move(*name);
  desc.classId = std::move(*classId);
  desc.entries.reserve(std::min<size_t>(*itemCount, 64));
  for (uint32_t i = 0; i < *itemCount; ++i) {
    auto entry = ParseOneDescriptorEntry(reader, limits, budget, depth, trackedStringKey,
                                         trackedStringReplaced);
    if (!entry) {
      return Unexpected(std::move(entry).error());
    }
    desc.entries.push_back(std::move(*entry));
  }
  return desc;
}

Expected<PsdDescriptor, PsdImportError> ParseVersionedDescriptor(ByteReader* reader,
                                                                 const PsdImportLimits& limits,
                                                                 PsdDescriptorBudget* budget,
                                                                 std::string_view trackedStringKey,
                                                                 bool* trackedStringReplaced) {
  const auto version = reader->readU32BE();
  if (!version || *version != kDescriptorVersion) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader->absoluteOffset(),
                                "Invalid action descriptor version"));
  }
  return ParseActionDescriptor(reader, limits, budget, 0, trackedStringKey, trackedStringReplaced);
}

std::optional<PsdRgba8> ParseColorDescriptor(const PsdDescriptor& colorDesc) {
  if (colorDesc.classId == "RGBC" || colorDesc.find("Rd  ") != nullptr) {
    return PsdRgba8{ClampUnitToU8(colorDesc.findNumber("Rd  ").value_or(0.0) / 255.0),
                    ClampUnitToU8(colorDesc.findNumber("Grn ").value_or(0.0) / 255.0),
                    ClampUnitToU8(colorDesc.findNumber("Bl  ").value_or(0.0) / 255.0), 255};
  }
  if (colorDesc.classId == "Grsc" || colorDesc.find("Gry ") != nullptr) {
    // SPEC: Photoshop gray descriptors store percent ink (0 = white, 100 = black).
    const double grayInk = std::clamp(colorDesc.findNumber("Gry ").value_or(0.0) / 100.0, 0.0, 1.0);
    const uint8_t v = ClampUnitToU8(1.0 - grayInk);
    return PsdRgba8{v, v, v, 255};
  }
  if (colorDesc.classId == "CMYC" || colorDesc.find("Cyn ") != nullptr) {
    return CmykToSrgb(colorDesc.findNumber("Cyn ").value_or(0.0) / 100.0,
                      colorDesc.findNumber("Mgnt").value_or(0.0) / 100.0,
                      colorDesc.findNumber("Ylw ").value_or(0.0) / 100.0,
                      colorDesc.findNumber("Blck").value_or(0.0) / 100.0);
  }
  if (colorDesc.classId == "HSBC" || colorDesc.find("H   ") != nullptr) {
    return HsbToSrgb(colorDesc.findNumber("H   ").value_or(0.0),
                     colorDesc.findNumber("Strt").value_or(0.0),
                     colorDesc.findNumber("Brgh").value_or(0.0));
  }
  return std::nullopt;
}

std::optional<PsdGradient> ParseGradientDescriptor(const PsdDescriptor& desc, size_t maxStops) {
  const auto* gradDesc = desc.findDescriptor("Grad");
  if (gradDesc == nullptr) {
    return std::nullopt;
  }
  PsdGradient gradient;
  if (const auto* gradForm = gradDesc->findEnum("GrdF"); gradForm && gradForm->valueId == "ClNs") {
    gradient.isNoise = true;
    return gradient;
  }
  if (const auto* typeEnum = desc.findEnum("Type")) {
    gradient.rawType = typeEnum->valueId;
    gradient.type = typeEnum->valueId == "Lnr "
                        ? PsdGradient::Type::Linear
                        : (typeEnum->valueId == "Rdl " ? PsdGradient::Type::Radial
                                                       : PsdGradient::Type::Unsupported);
  }
  gradient.angleDegrees = desc.findNumber("Angl").value_or(0.0);
  gradient.scalePercent = std::clamp(desc.findNumber("Scl ").value_or(100.0), 1.0, 1000.0);
  gradient.reverse = desc.findBool("Rvrs").value_or(false);
  gradient.alignWithLayer = desc.findBool("Algn").value_or(true);
  if (const auto* offsetDesc = desc.findDescriptor("Ofst")) {
    gradient.offsetXPercent =
        std::clamp(offsetDesc->findNumber("Hrzn").value_or(0.0), -1000.0, 1000.0);
    gradient.offsetYPercent =
        std::clamp(offsetDesc->findNumber("Vrtc").value_or(0.0), -1000.0, 1000.0);
  }
  const auto colorStops = ExtractGradientColorStops(*gradDesc, maxStops);
  if (colorStops.empty()) {
    return gradient;
  }
  const auto opacityStops = ExtractGradientOpacityStops(*gradDesc, maxStops);
  gradient.stops = MergeGradientStops(colorStops, opacityStops, maxStops, gradient.reverse);
  return gradient;
}

PsdVectorStroke::LineAlignment ParseStrokeAlignment(const PsdDescriptor& desc) {
  const auto* align = desc.findEnum("strokeStyleLineAlignment");
  if (align == nullptr) {
    return PsdVectorStroke::LineAlignment::Center;
  }
  if (align->valueId == "strokeStyleAlignInside") {
    return PsdVectorStroke::LineAlignment::Inside;
  }
  if (align->valueId == "strokeStyleAlignOutside") {
    return PsdVectorStroke::LineAlignment::Outside;
  }
  return PsdVectorStroke::LineAlignment::Center;
}

PsdVectorStroke ParseVectorStrokeDescriptor(const PsdDescriptor& desc, size_t maxStops,
                                            double dpiX) {
  PsdVectorStroke stroke;
  stroke.strokeEnabled = desc.findBool("strokeEnabled").value_or(false);
  stroke.fillEnabled = desc.findBool("fillEnabled").value_or(true);
  stroke.lineWidth = ResolveStrokeLineWidth(desc, dpiX);
  stroke.lineAlignment = ParseStrokeAlignment(desc);
  stroke.miterLimit =
      std::clamp(desc.findNumber("strokeStyleMiterLimit").value_or(100.0), 1.0, 1000.0);
  stroke.opacity =
      std::clamp(desc.findNumber("strokeStyleOpacity").value_or(100.0) / 100.0, 0.0, 1.0);
  if (const auto offsetUf = desc.findUnitFloat("strokeStyleLineDashOffset")) {
    stroke.dashOffset =
        (offsetUf->unit == "#Nne") ? offsetUf->value * stroke.lineWidth : offsetUf->value;
  } else {
    stroke.dashOffset = desc.findNumber("strokeStyleLineDashOffset").value_or(0.0);
  }
  ParseStrokeCapJoin(desc, &stroke);
  ParseStrokeDashArray(desc, &stroke);
  if (const auto* content = desc.findDescriptor("strokeStyleContent")) {
    if (const auto* clr = content->findDescriptor("Clr ")) {
      stroke.solidColor = ParseColorDescriptor(*clr);
    } else if (content->findDescriptor("Grad") != nullptr) {
      stroke.gradient = ParseGradientDescriptor(*content, maxStops);
    }
  }
  return stroke;
}

PsdOriginShape::Kind MapOriginShapeKind(int32_t originType) {
  switch (originType) {
    case 1: return PsdOriginShape::Kind::Rectangle;
    case 2: return PsdOriginShape::Kind::RoundedRectangle;
    case 4: return PsdOriginShape::Kind::Line;
    case 5: return PsdOriginShape::Kind::Ellipse;
    default: return PsdOriginShape::Kind::Unknown;
  }
}

bool PopulateOriginBBox(const PsdDescriptor& item, PsdOriginShape* shape) {
  const auto* bbox = item.findDescriptor("keyOriginShapeBBox");
  if (bbox == nullptr) {
    return false;
  }
  const auto top = bbox->findNumber("Top ");
  const auto left = bbox->findNumber("Left");
  const auto bottom = bbox->findNumber("Btom");
  const auto right = bbox->findNumber("Rght");
  if (!top || !left || !bottom || !right) {
    return false;
  }
  shape->top = *top;
  shape->left = *left;
  shape->bottom = *bottom;
  shape->right = *right;
  return true;
}

void PopulateOriginRadii(const PsdDescriptor& item, PsdOriginShape* shape) {
  const auto* radii = item.findDescriptor("keyOriginRRectRadii");
  if (radii == nullptr) {
    return;
  }
  shape->radiusTopLeft = std::max(0.0, radii->findNumber("topLeft").value_or(0.0));
  shape->radiusTopRight = std::max(0.0, radii->findNumber("topRight").value_or(0.0));
  shape->radiusBottomRight = std::max(0.0, radii->findNumber("bottomRight").value_or(0.0));
  shape->radiusBottomLeft = std::max(0.0, radii->findNumber("bottomLeft").value_or(0.0));
}

const PsdDescriptor* SingleOriginDescriptor(const PsdDescriptor& desc) {
  const auto* list = desc.findList("keyDescriptorList");
  if (list == nullptr || list->items.size() != 1) {
    return nullptr;
  }
  const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&list->items.front());
  return ptr != nullptr ? ptr->get() : nullptr;
}

std::optional<PsdOriginShape> ParseOriginShapeDescriptor(const PsdDescriptor& desc) {
  const PsdDescriptor* item = SingleOriginDescriptor(desc);
  if (item == nullptr || HasNonIdentityOriginTransform(*item)) {
    return std::nullopt;
  }
  PsdOriginShape shape;
  shape.invalidated = item->findBool("keyShapeInvalidated").value_or(true);
  shape.kind = MapOriginShapeKind(item->findLong("keyOriginType").value_or(0));
  if (!PopulateOriginBBox(*item, &shape) || HasTransformedBoxCorners(*item, shape)) {
    return std::nullopt;
  }
  PopulateOriginRadii(*item, &shape);
  return shape;
}

Expected<PsdTextData, PsdImportError> ParseTypeToolBlock(std::span<const uint8_t> blockBytes,
                                                         const PsdImportLimits& limits,
                                                         PsdDescriptorBudget* budget) {
  ByteReader reader(blockBytes);
  const auto version = reader.readU16BE();
  if (!version || *version != 1) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader.absoluteOffset(),
                                "Unsupported TySh block version"));
  }
  PsdTextData result;
  if (!ReadFiniteTyShTransform(&reader, &result)) {
    return Unexpected(DescError(PsdImportErrorCode::MalformedLayerSection, reader.absoluteOffset(),
                                "Malformed or non-finite TySh header or transform"));
  }
  bool hadReplacement = false;
  auto textDesc = ParseVersionedDescriptor(&reader, limits, budget, "Txt ", &hadReplacement);
  if (!textDesc) {
    return Unexpected(std::move(textDesc).error());
  }
  result.hadInvalidChars = hadReplacement;
  if (const auto* txt = textDesc->findString("Txt ")) {
    result.text = *txt;
  }
  if (const auto* engineData = textDesc->findRawData("EngineData")) {
    const std::string_view engineView(
        reinterpret_cast<const char*>(engineData->bytes.data()),
        std::min<size_t>(engineData->bytes.size(), limits.maxRawDescriptorBytes));
    result.fontSizePoints = ParseAsciiDoubleAfter(engineView, "/FontSize");
    result.fillColor = ParseEngineDataFillColor(engineView);
    result.fontName = ParseEngineDataFontName(engineView, limits.maxStringBytes);
  }
  return result;
}

}  // namespace donner::editor::psd_import
