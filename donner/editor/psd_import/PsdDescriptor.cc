#include "donner/editor/psd_import/PsdDescriptor.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "donner/base/parser/NumberParser.h"

namespace donner::editor::psd_import {

namespace {

constexpr uint32_t kDescriptorVersion = 16;

uint8_t ClampUnitToU8(double v) {
  if (!std::isfinite(v)) {
    return 0;
  }
  const double clamped = std::clamp(v, 0.0, 1.0);
  return static_cast<uint8_t>(std::lround(clamped * 255.0));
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

Expected<std::string, PsdImportError> ReadKeyOrClassId(ByteReader* reader, size_t maxBytes) {
  const auto length = reader->readU32BE();
  if (!length) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Truncated descriptor key or class ID length"});
  }
  const size_t actualLength = (*length == 0) ? 4U : static_cast<size_t>(*length);
  if (actualLength > maxBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Descriptor key or class ID exceeds string limit"});
  }
  const auto bytes = reader->readBytes(actualLength);
  if (!bytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Truncated descriptor key or class ID"});
  }
  return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

Expected<std::string, PsdImportError> ReadBoundedUnicodeString(ByteReader* reader, size_t maxBytes,
                                                               bool* hadReplacement = nullptr) {
  const auto codeUnitCount = reader->readU32BE();
  if (!codeUnitCount) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Truncated descriptor Unicode string length"});
  }
  uint64_t byteCount = 0;
  if (!CheckedMultiply(*codeUnitCount, 2, &byteCount)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Descriptor Unicode string length overflow"});
  }
  if (byteCount > reader->remaining()) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Descriptor Unicode string extends past buffer"});
  }
  if (*codeUnitCount > maxBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Descriptor Unicode string exceeds string limit"});
  }
  const auto bytes = reader->readBytes(static_cast<size_t>(byteCount));
  if (!bytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Truncated descriptor Unicode string bytes"});
  }
  auto decoded = DecodeUtf16BeToUtf8(*bytes, maxBytes, hadReplacement);
  if (!decoded) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Decoded descriptor Unicode string exceeds string limit"});
  }
  return std::move(*decoded);
}

Expected<void, PsdImportError> SkipReferenceItem(ByteReader* reader, const PsdImportLimits& limits,
                                                 PsdDescriptorBudget* budget) {
  const auto itemCount = reader->readU32BE();
  if (!itemCount) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Truncated descriptor reference count"});
  }
  if (*itemCount > limits.maxDescriptorItems) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Descriptor reference count exceeds limit"});
  }

  for (uint32_t i = 0; i < *itemCount; ++i) {
    if (budget->totalItems >= limits.maxTotalDescriptorItems) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Total descriptor item budget exceeded"});
    }
    ++budget->totalItems;

    const auto refType = reader->readFourCC();
    if (!refType) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor reference type"});
    }
    if (*refType == "prop") {
      if (auto s = ReadBoundedUnicodeString(reader, limits.maxStringBytes); !s) {
        return Unexpected(std::move(s).error());
      }
      if (auto k1 = ReadKeyOrClassId(reader, limits.maxStringBytes); !k1) {
        return Unexpected(std::move(k1).error());
      }
      if (auto k2 = ReadKeyOrClassId(reader, limits.maxStringBytes); !k2) {
        return Unexpected(std::move(k2).error());
      }
    } else if (*refType == "Clss") {
      if (auto s = ReadBoundedUnicodeString(reader, limits.maxStringBytes); !s) {
        return Unexpected(std::move(s).error());
      }
      if (auto k = ReadKeyOrClassId(reader, limits.maxStringBytes); !k) {
        return Unexpected(std::move(k).error());
      }
    } else if (*refType == "Enmr") {
      if (auto s = ReadBoundedUnicodeString(reader, limits.maxStringBytes); !s) {
        return Unexpected(std::move(s).error());
      }
      for (int k = 0; k < 3; ++k) {
        if (auto id = ReadKeyOrClassId(reader, limits.maxStringBytes); !id) {
          return Unexpected(std::move(id).error());
        }
      }
    } else if (*refType == "rele") {
      if (auto s = ReadBoundedUnicodeString(reader, limits.maxStringBytes); !s) {
        return Unexpected(std::move(s).error());
      }
      if (auto k = ReadKeyOrClassId(reader, limits.maxStringBytes); !k) {
        return Unexpected(std::move(k).error());
      }
      if (!reader->readU32BE()) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         reader->absoluteOffset(),
                                         "Malformed descriptor offset reference"});
      }
    } else if (*refType == "Idnt" || *refType == "indx") {
      if (!reader->readU32BE()) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         reader->absoluteOffset(),
                                         "Malformed descriptor identifier reference"});
      }
    } else if (*refType == "name") {
      if (auto s = ReadBoundedUnicodeString(reader, limits.maxStringBytes); !s) {
        return Unexpected(std::move(s).error());
      }
    } else {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Unsupported descriptor reference type"});
    }
  }
  return {};
}

Expected<PsdDescriptorVariant, PsdImportError> ParseDescriptorValue(
    ByteReader* reader, FourCC osType, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    size_t depth, std::string_view key, std::string_view trackedStringKey,
    bool* trackedStringReplaced) {
  if (osType == "Objc" || osType == "GlbO") {
    auto nested = ParseActionDescriptor(reader, limits, budget, depth + 1, trackedStringKey,
                                        trackedStringReplaced);
    if (!nested) {
      return Unexpected(std::move(nested).error());
    }
    return PsdDescriptorVariant(std::make_unique<PsdDescriptor>(std::move(*nested)));
  }

  if (osType == "VlLs") {
    if (depth + 1 > limits.maxDescriptorDepth) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Action descriptor nesting depth exceeds limit"});
    }
    const auto listCount = reader->readU32BE();
    if (!listCount) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor list count"});
    }
    if (*listCount > limits.maxDescriptorItems) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Descriptor list count exceeds limit"});
    }
    auto list = std::make_unique<PsdDescriptorList>();
    list->items.reserve(std::min<size_t>(*listCount, 64));
    for (uint32_t i = 0; i < *listCount; ++i) {
      if (budget->totalItems >= limits.maxTotalDescriptorItems) {
        return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded,
                                         reader->absoluteOffset(),
                                         "Total descriptor item budget exceeded"});
      }
      ++budget->totalItems;
      const auto itemType = reader->readFourCC();
      if (!itemType) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         reader->absoluteOffset(),
                                         "Truncated descriptor list item type"});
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

  if (osType == "doub") {
    const auto val = reader->readF64BE();
    if (!val) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(), "Truncated descriptor double"});
    }
    return PsdDescriptorVariant(*val);
  }

  if (osType == "UntF") {
    const auto unit = reader->readFourCC();
    const auto val = reader->readF64BE();
    if (!unit || !val) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor unit float"});
    }
    return PsdDescriptorVariant(PsdUnitFloat{*unit, *val});
  }

  if (osType == "TEXT") {
    bool* trackPtr =
        (!trackedStringKey.empty() && key == trackedStringKey) ? trackedStringReplaced : nullptr;
    auto str = ReadBoundedUnicodeString(reader, limits.maxStringBytes, trackPtr);
    if (!str) {
      return Unexpected(std::move(str).error());
    }
    return PsdDescriptorVariant(std::move(*str));
  }

  if (osType == "enum") {
    auto typeId = ReadKeyOrClassId(reader, limits.maxStringBytes);
    if (!typeId) {
      return Unexpected(std::move(typeId).error());
    }
    auto valueId = ReadKeyOrClassId(reader, limits.maxStringBytes);
    if (!valueId) {
      return Unexpected(std::move(valueId).error());
    }
    return PsdDescriptorVariant(PsdEnumValue{std::move(*typeId), std::move(*valueId)});
  }

  if (osType == "long") {
    const auto val = reader->readI32BE();
    if (!val) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(), "Truncated descriptor integer"});
    }
    return PsdDescriptorVariant(*val);
  }

  if (osType == "comp") {
    const auto bits = reader->readU64BE();
    if (!bits) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor 64-bit integer"});
    }
    return PsdDescriptorVariant(static_cast<int64_t>(*bits));
  }

  if (osType == "bool") {
    const auto val = reader->readU8();
    if (!val) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(), "Truncated descriptor boolean"});
    }
    return PsdDescriptorVariant(*val != 0);
  }

  if (osType == "type" || osType == "GlbC") {
    auto name = ReadBoundedUnicodeString(reader, limits.maxStringBytes);
    if (!name) {
      return Unexpected(std::move(name).error());
    }
    auto classId = ReadKeyOrClassId(reader, limits.maxStringBytes);
    if (!classId) {
      return Unexpected(std::move(classId).error());
    }
    return PsdDescriptorVariant(PsdClassValue{std::move(*name), std::move(*classId)});
  }

  if (osType == "tdta" || osType == "alis" || osType == "Pth ") {
    const auto byteLen = reader->readU32BE();
    if (!byteLen) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor raw data length"});
    }
    if (*byteLen > limits.maxRawDescriptorBytes) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Descriptor raw data exceeds per-field limit"});
    }
    uint64_t nextTotalRaw = 0;
    if (!CheckedAdd(budget->totalRawBytes, *byteLen, &nextTotalRaw) ||
        nextTotalRaw > limits.maxTotalRawDescriptorBytes) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Descriptor raw data exceeds aggregate limit"});
    }
    if (*byteLen > reader->remaining()) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Descriptor raw data extends past buffer"});
    }
    const auto bytes = reader->readBytes(*byteLen);
    if (!bytes) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor raw data payload"});
    }
    budget->totalRawBytes = static_cast<size_t>(nextTotalRaw);
    return PsdDescriptorVariant(PsdRawData{std::vector<uint8_t>(bytes->begin(), bytes->end())});
  }

  if (osType == "obj ") {
    auto skipped = SkipReferenceItem(reader, limits, budget);
    if (!skipped) {
      return Unexpected(std::move(skipped).error());
    }
    return PsdDescriptorVariant(PsdRawData{});
  }

  return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                   reader->absoluteOffset(),
                                   "Unsupported descriptor OSType: " + osType.str()});
}

PsdRgba8 HsbToSrgb(double hDegrees, double sPercent, double bPercent) {
  const double h = std::fmod(std::fmod(hDegrees, 360.0) + 360.0, 360.0) / 60.0;
  const double s = std::clamp(sPercent / 100.0, 0.0, 1.0);
  const double v = std::clamp(bPercent / 100.0, 0.0, 1.0);
  const double c = v * s;
  const double x = c * (1.0 - std::abs(std::fmod(h, 2.0) - 1.0));
  const double m = v - c;
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  if (h < 1.0) {
    r = c;
    g = x;
  } else if (h < 2.0) {
    r = x;
    g = c;
  } else if (h < 3.0) {
    g = c;
    b = x;
  } else if (h < 4.0) {
    g = x;
    b = c;
  } else if (h < 5.0) {
    r = x;
    b = c;
  } else {
    r = c;
    b = x;
  }
  return PsdRgba8{ClampUnitToU8(r + m), ClampUnitToU8(g + m), ClampUnitToU8(b + m), 255};
}

size_t FindEngineKey(std::string_view text, std::string_view key, size_t start = 0) {
  bool inParen = false;
  for (size_t i = start; i < text.size(); ++i) {
    const char ch = text[i];
    if (inParen) {
      if (ch == '\\' && i + 1 < text.size()) {
        ++i;
      } else if (ch == ')') {
        inParen = false;
      }
      continue;
    }
    if (ch == '(') {
      inParen = true;
      continue;
    }
    if (ch == key.front() && text.substr(i, key.size()) == key) {
      const size_t after = i + key.size();
      if (after >= text.size() || !IsEngineKeyChar(text[after])) {
        return i;
      }
    }
  }
  return std::string_view::npos;
}

std::optional<double> ParseEngineNumberAt(std::string_view text, size_t* inOutIndex) {
  size_t i = *inOutIndex;
  while (i < text.size() && IsAsciiSpace(text[i])) {
    ++i;
  }
  if (i >= text.size() || !IsNumberStart(text[i])) {
    return std::nullopt;
  }
  const std::string_view tail = text.substr(i, std::min<size_t>(48, text.size() - i));
  auto parsed = parser::NumberParser::Parse(tail);
  if (!parsed.hasResult() || !std::isfinite(parsed.result().number)) {
    return std::nullopt;
  }
  const size_t end = i + parsed.result().consumedChars;
  if (end < text.size() && !IsAsciiSpace(text[end]) && text[end] != ']' && text[end] != '>' &&
      text[end] != '/') {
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

std::optional<std::string_view> SliceEngineDict(std::string_view text, size_t startAfterOpen) {
  size_t depth = 1;
  bool inParen = false;
  for (size_t i = startAfterOpen; i < text.size(); ++i) {
    const char ch = text[i];
    if (inParen) {
      if (ch == '\\' && i + 1 < text.size()) {
        ++i;
      } else if (ch == ')') {
        inParen = false;
      }
      continue;
    }
    if (ch == '(') {
      inParen = true;
    } else if (ch == '<' && i + 1 < text.size() && text[i + 1] == '<') {
      ++depth;
      ++i;
    } else if (ch == '>' && i + 1 < text.size() && text[i + 1] == '>') {
      --depth;
      if (depth == 0) {
        return text.substr(startAfterOpen, i - startAfterOpen);
      }
      ++i;
    }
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
  if (cursor + 1 >= text.size() || text[cursor] != '<' || text[cursor + 1] != '<') {
    return std::nullopt;
  }
  const auto dict = SliceEngineDict(text, cursor + 2);
  if (!dict) {
    return std::nullopt;
  }
  const size_t valuesPos = FindEngineKey(*dict, "/Values");
  if (valuesPos == std::string_view::npos) {
    return std::nullopt;
  }
  const size_t openBracket = dict->find('[', valuesPos);
  const size_t closeBracket = dict->find(']', valuesPos);
  if (openBracket == std::string_view::npos || closeBracket == std::string_view::npos ||
      closeBracket <= openBracket) {
    return std::nullopt;
  }
  const std::string_view list = dict->substr(openBracket + 1, closeBracket - openBracket - 1);
  std::vector<double> values;
  size_t i = 0;
  while (values.size() < 4) {
    const auto val = ParseEngineNumberAt(list, &i);
    if (!val) {
      break;
    }
    values.push_back(*val);
  }
  if (values.size() != 4) {
    return std::nullopt;
  }
  // SPEC: EngineData FillColor values are ordered [A, R, G, B] in [0, 1].
  return PsdRgba8{ClampUnitToU8(values[1]), ClampUnitToU8(values[2]), ClampUnitToU8(values[3]),
                  ClampUnitToU8(values[0])};
}

std::optional<std::string> ParseEngineDataFontName(std::string_view text, size_t maxStringBytes) {
  const size_t fontSetPos = FindEngineKey(text, "/FontSet");
  if (fontSetPos == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view slice =
      text.substr(fontSetPos, std::min<size_t>(1024, text.size() - fontSetPos));
  const size_t namePos = FindEngineKey(slice, "/Name");
  if (namePos == std::string_view::npos) {
    return std::nullopt;
  }
  const size_t openParen = slice.find('(', namePos);
  if (openParen == std::string_view::npos) {
    return std::nullopt;
  }
  std::string raw;
  for (size_t i = openParen + 1; i < slice.size() && raw.size() < 512; ++i) {
    const char ch = slice[i];
    if (ch == '\\' && i + 1 < slice.size()) {
      const char next = slice[i + 1];
      if (next >= '0' && next <= '7') {
        uint32_t oct = 0;
        size_t consumed = 0;
        while (consumed < 3 && i + 1 + consumed < slice.size()) {
          const char d = slice[i + 1 + consumed];
          if (d < '0' || d > '7') {
            break;
          }
          oct = (oct << 3) | static_cast<uint32_t>(d - '0');
          ++consumed;
        }
        raw.push_back(static_cast<char>(oct & 0xFFU));
        i += consumed;
        continue;
      }
      raw.push_back(next);
      ++i;
      continue;
    }
    if (ch == ')') {
      break;
    }
    raw.push_back(ch);
  }
  // SPEC: PostScript/EngineData strings prefix UTF-16BE with a 0xFE 0xFF BOM.
  if (raw.size() >= 2 && static_cast<uint8_t>(raw[0]) == 0xFEU &&
      static_cast<uint8_t>(raw[1]) == 0xFFU) {
    size_t payloadSize = raw.size() - 2;
    if ((payloadSize & 1U) != 0) {
      --payloadSize;
    }
    const std::span<const uint8_t> utf16(reinterpret_cast<const uint8_t*>(raw.data() + 2),
                                         payloadSize);
    if (auto decoded = DecodeUtf16BeToUtf8(utf16, std::min<size_t>(256, maxStringBytes))) {
      return decoded;
    }
    return std::nullopt;
  }
  return raw.empty() ? std::nullopt : std::optional<std::string>(SanitizeForXml(raw));
}

PsdRgba8 LerpColor(PsdRgba8 a, PsdRgba8 b, double t) {
  const double u = std::clamp(t, 0.0, 1.0);
  auto lerpCh = [u](uint8_t c0, uint8_t c1) -> uint8_t {
    return static_cast<uint8_t>(
        std::lround(static_cast<double>(c0) + u * (static_cast<double>(c1) - c0)));
  };
  return PsdRgba8{lerpCh(a.r, b.r), lerpCh(a.g, b.g), lerpCh(a.b, b.b), 255};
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
  if (v == nullptr) {
    return nullptr;
  }
  return std::get_if<PsdEnumValue>(v);
}

const std::string* PsdDescriptor::findString(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  if (v == nullptr) {
    return nullptr;
  }
  return std::get_if<std::string>(v);
}

const PsdDescriptor* PsdDescriptor::findDescriptor(std::string_view key) const
    UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  if (v == nullptr) {
    return nullptr;
  }
  if (const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(v)) {
    return ptr->get();
  }
  return nullptr;
}

const PsdDescriptorList* PsdDescriptor::findList(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  if (v == nullptr) {
    return nullptr;
  }
  if (const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptorList>>(v)) {
    return ptr->get();
  }
  return nullptr;
}

const PsdRawData* PsdDescriptor::findRawData(std::string_view key) const UTILS_LIFETIME_BOUND {
  const auto* v = find(key);
  if (v == nullptr) {
    return nullptr;
  }
  return std::get_if<PsdRawData>(v);
}

PsdRgba8 CmykToSrgb(double c, double m, double y, double k, uint8_t alpha) {
  const double cc = std::clamp(c, 0.0, 1.0);
  const double mm = std::clamp(m, 0.0, 1.0);
  const double yy = std::clamp(y, 0.0, 1.0);
  const double kk = std::clamp(k, 0.0, 1.0);
  const double r = (1.0 - cc) * (1.0 - kk);
  const double g = (1.0 - mm) * (1.0 - kk);
  const double b = (1.0 - yy) * (1.0 - kk);
  return PsdRgba8{ClampUnitToU8(r), ClampUnitToU8(g), ClampUnitToU8(b), alpha};
}

Expected<PsdDescriptor, PsdImportError> ParseActionDescriptor(
    ByteReader* reader, const PsdImportLimits& limits, PsdDescriptorBudget* budget, size_t depth,
    std::string_view trackedStringKey, bool* trackedStringReplaced) {
  if (depth > limits.maxDescriptorDepth) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Action descriptor nesting depth exceeds limit"});
  }

  PsdDescriptor desc;
  auto name = ReadBoundedUnicodeString(reader, limits.maxStringBytes);
  if (!name) {
    return Unexpected(std::move(name).error());
  }
  auto classId = ReadKeyOrClassId(reader, limits.maxStringBytes);
  if (!classId) {
    return Unexpected(std::move(classId).error());
  }
  const auto itemCount = reader->readU32BE();
  if (!itemCount) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Truncated action descriptor header"});
  }
  if (*itemCount > limits.maxDescriptorItems) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Action descriptor item count exceeds limit"});
  }

  desc.name = std::move(*name);
  desc.classId = std::move(*classId);
  desc.entries.reserve(std::min<size_t>(*itemCount, 64));

  for (uint32_t i = 0; i < *itemCount; ++i) {
    if (budget->totalItems >= limits.maxTotalDescriptorItems) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Total descriptor item budget exceeded"});
    }
    ++budget->totalItems;

    auto key = ReadKeyOrClassId(reader, limits.maxStringBytes);
    if (!key) {
      return Unexpected(std::move(key).error());
    }
    const auto osType = reader->readFourCC();
    if (!osType) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated descriptor entry type"});
    }
    auto value = ParseDescriptorValue(reader, *osType, limits, budget, depth, *key,
                                      trackedStringKey, trackedStringReplaced);
    if (!value) {
      return Unexpected(std::move(value).error());
    }
    desc.entries.push_back(PsdDescriptorEntry{std::move(*key), std::move(*value)});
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
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Invalid action descriptor version"});
  }
  return ParseActionDescriptor(reader, limits, budget, 0, trackedStringKey, trackedStringReplaced);
}

std::optional<PsdRgba8> ParseColorDescriptor(const PsdDescriptor& colorDesc) {
  if (colorDesc.classId == "RGBC" || colorDesc.find("Rd  ") != nullptr) {
    const double r = colorDesc.findNumber("Rd  ").value_or(0.0);
    const double g = colorDesc.findNumber("Grn ").value_or(0.0);
    const double b = colorDesc.findNumber("Bl  ").value_or(0.0);
    return PsdRgba8{ClampUnitToU8(r / 255.0), ClampUnitToU8(g / 255.0), ClampUnitToU8(b / 255.0),
                    255};
  }
  if (colorDesc.classId == "Grsc" || colorDesc.find("Gry ") != nullptr) {
    // SPEC: Photoshop gray descriptors store percent ink (0 = white, 100 = black).
    const double grayInk = std::clamp(colorDesc.findNumber("Gry ").value_or(0.0) / 100.0, 0.0, 1.0);
    const uint8_t v = ClampUnitToU8(1.0 - grayInk);
    return PsdRgba8{v, v, v, 255};
  }
  if (colorDesc.classId == "CMYC" || colorDesc.find("Cyn ") != nullptr) {
    const double c = colorDesc.findNumber("Cyn ").value_or(0.0) / 100.0;
    const double m = colorDesc.findNumber("Mgnt").value_or(0.0) / 100.0;
    const double y = colorDesc.findNumber("Ylw ").value_or(0.0) / 100.0;
    const double k = colorDesc.findNumber("Blck").value_or(0.0) / 100.0;
    return CmykToSrgb(c, m, y, k);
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
  if (const auto* gradForm = gradDesc->findEnum("GrdF")) {
    if (gradForm->valueId == "ClNs") {
      gradient.isNoise = true;
      return gradient;
    }
  }

  if (const auto* typeEnum = desc.findEnum("Type")) {
    gradient.rawType = typeEnum->valueId;
    if (typeEnum->valueId == "Lnr ") {
      gradient.type = PsdGradient::Type::Linear;
    } else if (typeEnum->valueId == "Rdl ") {
      gradient.type = PsdGradient::Type::Radial;
    } else {
      gradient.type = PsdGradient::Type::Unsupported;
    }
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

  struct RawColorStop {
    double offset = 0.0;
    PsdRgba8 color{0, 0, 0, 255};
  };
  struct RawOpacityStop {
    double offset = 0.0;
    uint8_t alpha = 255;
  };
  std::vector<RawColorStop> colorStops;
  std::vector<RawOpacityStop> opacityStops;

  if (const auto* colorList = gradDesc->findList("Clrs")) {
    for (const auto& item : colorList->items) {
      if (colorStops.size() >= maxStops) {
        break;
      }
      const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&item);
      if (ptr == nullptr || *ptr == nullptr) {
        continue;
      }
      const double location =
          std::clamp(static_cast<double>((*ptr)->findLong("Lctn").value_or(0)) / 4096.0, 0.0, 1.0);
      PsdRgba8 color{0, 0, 0, 255};
      if (const auto* clrDesc = (*ptr)->findDescriptor("Clr ")) {
        if (const auto parsed = ParseColorDescriptor(*clrDesc)) {
          color = *parsed;
        }
      }
      colorStops.push_back(RawColorStop{location, color});
    }
  }
  if (const auto* trnsList = gradDesc->findList("Trns")) {
    for (const auto& item : trnsList->items) {
      if (opacityStops.size() >= maxStops) {
        break;
      }
      const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&item);
      if (ptr == nullptr || *ptr == nullptr) {
        continue;
      }
      const double location =
          std::clamp(static_cast<double>((*ptr)->findLong("Lctn").value_or(0)) / 4096.0, 0.0, 1.0);
      const double opacity =
          std::clamp((*ptr)->findNumber("Opct").value_or(100.0) / 100.0, 0.0, 1.0);
      opacityStops.push_back(RawOpacityStop{location, ClampUnitToU8(opacity)});
    }
  }

  std::sort(colorStops.begin(), colorStops.end(),
            [](const RawColorStop& a, const RawColorStop& b) { return a.offset < b.offset; });
  std::sort(opacityStops.begin(), opacityStops.end(),
            [](const RawOpacityStop& a, const RawOpacityStop& b) { return a.offset < b.offset; });

  if (colorStops.empty()) {
    return gradient;
  }

  auto sampleOpacity = [&](double offset) -> uint8_t {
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
        const double t = (offset - opacityStops[i - 1].offset) / span;
        const double a =
            opacityStops[i - 1].alpha + t * (static_cast<double>(opacityStops[i].alpha) -
                                             static_cast<double>(opacityStops[i - 1].alpha));
        return static_cast<uint8_t>(std::lround(std::clamp(a, 0.0, 255.0)));
      }
    }
    return opacityStops.back().alpha;
  };

  auto sampleColor = [&](double offset) -> PsdRgba8 {
    if (offset <= colorStops.front().offset) {
      return colorStops.front().color;
    }
    for (size_t i = 1; i < colorStops.size(); ++i) {
      if (offset <= colorStops[i].offset) {
        const double span = colorStops[i].offset - colorStops[i - 1].offset;
        if (span <= 0.0) {
          return colorStops[i].color;
        }
        return LerpColor(colorStops[i - 1].color, colorStops[i].color,
                         (offset - colorStops[i - 1].offset) / span);
      }
    }
    return colorStops.back().color;
  };

  const size_t stopBudget = std::max<size_t>(maxStops, 1) * 2;
  for (const auto& cs : colorStops) {
    if (gradient.stops.size() >= stopBudget) {
      break;
    }
    PsdRgba8 color = cs.color;
    color.a = sampleOpacity(cs.offset);
    gradient.stops.push_back(PsdGradientStop{cs.offset, color});
  }
  for (const auto& os : opacityStops) {
    if (gradient.stops.size() >= stopBudget) {
      break;
    }
    const bool matchesColor = std::any_of(
        colorStops.begin(), colorStops.end(),
        [&os](const RawColorStop& cs) { return std::abs(cs.offset - os.offset) < 1e-6; });
    if (matchesColor) {
      continue;
    }
    PsdRgba8 color = sampleColor(os.offset);
    color.a = os.alpha;
    gradient.stops.push_back(PsdGradientStop{os.offset, color});
  }
  std::stable_sort(
      gradient.stops.begin(), gradient.stops.end(),
      [](const PsdGradientStop& a, const PsdGradientStop& b) { return a.offset < b.offset; });

  if (gradient.reverse) {
    for (auto& stop : gradient.stops) {
      stop.offset = 1.0 - stop.offset;
    }
    std::reverse(gradient.stops.begin(), gradient.stops.end());
  }

  return gradient;
}

PsdVectorStroke ParseVectorStrokeDescriptor(const PsdDescriptor& desc, size_t maxStops,
                                            double dpiX) {
  PsdVectorStroke stroke;
  stroke.strokeEnabled = desc.findBool("strokeEnabled").value_or(false);
  stroke.fillEnabled = desc.findBool("fillEnabled").value_or(true);
  stroke.lineWidth = 1.0;
  if (const auto widthUf = desc.findUnitFloat("strokeStyleLineWidth")) {
    const double scaled =
        (widthUf->unit == "#Pnt") ? widthUf->value * (dpiX / 72.0) : widthUf->value;
    stroke.lineWidth = std::max(0.0, scaled);
  } else if (const auto widthNum = desc.findNumber("strokeStyleLineWidth")) {
    stroke.lineWidth = std::max(0.0, *widthNum);
  }
  stroke.miterLimit =
      std::clamp(desc.findNumber("strokeStyleMiterLimit").value_or(100.0), 1.0, 1000.0);
  stroke.opacity =
      std::clamp(desc.findNumber("strokeStyleOpacity").value_or(100.0) / 100.0, 0.0, 1.0);

  // SPEC: Photoshop stores #Nne vector stroke dash values as multiples of stroke line width.
  if (const auto offsetUf = desc.findUnitFloat("strokeStyleLineDashOffset")) {
    stroke.dashOffset =
        (offsetUf->unit == "#Nne") ? offsetUf->value * stroke.lineWidth : offsetUf->value;
  } else {
    stroke.dashOffset = desc.findNumber("strokeStyleLineDashOffset").value_or(0.0);
  }

  if (const auto* cap = desc.findEnum("strokeStyleLineCapType")) {
    if (cap->valueId == "strokeStyleRoundCap") {
      stroke.lineCap = PsdVectorStroke::LineCap::Round;
    } else if (cap->valueId == "strokeStyleSquareCap") {
      stroke.lineCap = PsdVectorStroke::LineCap::Square;
    }
  }
  if (const auto* join = desc.findEnum("strokeStyleLineJoinType")) {
    if (join->valueId == "strokeStyleRoundJoin") {
      stroke.lineJoin = PsdVectorStroke::LineJoin::Round;
    } else if (join->valueId == "strokeStyleBevelJoin") {
      stroke.lineJoin = PsdVectorStroke::LineJoin::Bevel;
    }
  }

  if (const auto* dashList = desc.findList("strokeStyleLineDashSet")) {
    for (const auto& item : dashList->items) {
      if (stroke.dashArray.size() >= 64) {
        break;
      }
      double dashVal = 0.0;
      if (const auto* uf = std::get_if<PsdUnitFloat>(&item)) {
        dashVal = (uf->unit == "#Nne") ? uf->value * stroke.lineWidth : uf->value;
      } else if (const auto* d = std::get_if<double>(&item)) {
        dashVal = *d;
      } else {
        continue;
      }
      if (std::isfinite(dashVal) && dashVal >= 0.0) {
        stroke.dashArray.push_back(dashVal);
      }
    }
  }

  if (const auto* content = desc.findDescriptor("strokeStyleContent")) {
    if (const auto* clr = content->findDescriptor("Clr ")) {
      stroke.solidColor = ParseColorDescriptor(*clr);
    } else if (content->findDescriptor("Grad") != nullptr) {
      stroke.gradient = ParseGradientDescriptor(*content, maxStops);
    }
  }
  return stroke;
}

std::optional<PsdOriginShape> ParseOriginShapeDescriptor(const PsdDescriptor& desc) {
  const auto* list = desc.findList("keyDescriptorList");
  if (list == nullptr || list->items.size() != 1) {
    return std::nullopt;
  }
  const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&list->items.front());
  if (ptr == nullptr || *ptr == nullptr) {
    return std::nullopt;
  }
  const PsdDescriptor& item = **ptr;
  PsdOriginShape shape;
  shape.invalidated = item.findBool("keyShapeInvalidated").value_or(true);
  const int32_t originType = item.findLong("keyOriginType").value_or(0);
  switch (originType) {
    case 1: shape.kind = PsdOriginShape::Kind::Rectangle; break;
    case 2: shape.kind = PsdOriginShape::Kind::RoundedRectangle; break;
    case 4: shape.kind = PsdOriginShape::Kind::Line; break;
    case 5: shape.kind = PsdOriginShape::Kind::Ellipse; break;
    default: shape.kind = PsdOriginShape::Kind::Unknown; break;
  }

  const auto* bbox = item.findDescriptor("keyOriginShapeBBox");
  if (bbox == nullptr) {
    return std::nullopt;
  }
  const auto top = bbox->findNumber("Top ");
  const auto left = bbox->findNumber("Left");
  const auto bottom = bbox->findNumber("Btom");
  const auto right = bbox->findNumber("Rght");
  if (!top || !left || !bottom || !right) {
    return std::nullopt;
  }
  shape.top = *top;
  shape.left = *left;
  shape.bottom = *bottom;
  shape.right = *right;

  if (const auto* radii = item.findDescriptor("keyOriginRRectRadii")) {
    shape.radiusTopLeft = std::max(0.0, radii->findNumber("topLeft").value_or(0.0));
    shape.radiusTopRight = std::max(0.0, radii->findNumber("topRight").value_or(0.0));
    shape.radiusBottomRight = std::max(0.0, radii->findNumber("bottomRight").value_or(0.0));
    shape.radiusBottomLeft = std::max(0.0, radii->findNumber("bottomLeft").value_or(0.0));
  }
  return shape;
}

Expected<PsdTextData, PsdImportError> ParseTypeToolBlock(std::span<const uint8_t> blockBytes,
                                                         const PsdImportLimits& limits,
                                                         PsdDescriptorBudget* budget) {
  ByteReader reader(blockBytes);
  const auto version = reader.readU16BE();
  if (!version || *version != 1) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader.absoluteOffset(), "Unsupported TySh block version"});
  }
  PsdTextData result;
  const auto xx = reader.readF64BE();
  const auto xy = reader.readF64BE();
  const auto yx = reader.readF64BE();
  const auto yy = reader.readF64BE();
  const auto tx = reader.readF64BE();
  const auto ty = reader.readF64BE();
  const auto textVersion = reader.readU16BE();
  if (!xx || !xy || !yx || !yy || !tx || !ty || !textVersion || *textVersion != 50) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader.absoluteOffset(),
                                     "Malformed TySh header or transform"});
  }
  if (!std::isfinite(*xx) || !std::isfinite(*xy) || !std::isfinite(*yx) || !std::isfinite(*yy) ||
      !std::isfinite(*tx) || !std::isfinite(*ty)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader.absoluteOffset(), "Non-finite TySh transform value"});
  }
  result.xx = *xx;
  result.xy = *xy;
  result.yx = *yx;
  result.yy = *yy;
  result.tx = *tx;
  result.ty = *ty;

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
