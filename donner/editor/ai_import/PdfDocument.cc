#include "donner/editor/ai_import/PdfDocument.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "donner/editor/ai_import/PdfStreamFilters.h"

namespace donner::editor::ai_import {
namespace {

constexpr std::size_t kHeaderScanBytes = 1'024u;
constexpr std::size_t kStartXrefTailBytes = 4'096u;
constexpr std::size_t kMaxLiteralStringNesting = 64u;
constexpr std::size_t kMaxXrefFieldWidth = 8u;

bool IsWhitespace(uint8_t byte) {
  return byte == 0x00 || byte == '\t' || byte == '\n' || byte == '\f' || byte == '\r' ||
         byte == ' ';
}

bool IsDelimiter(uint8_t byte) {
  switch (byte) {
    case '(':
    case ')':
    case '<':
    case '>':
    case '[':
    case ']':
    case '{':
    case '}':
    case '/':
    case '%': return true;
    default: return false;
  }
}

int HexVal(uint8_t byte) {
  if (byte >= '0' && byte <= '9') {
    return byte - '0';
  }
  if (byte >= 'A' && byte <= 'F') {
    return 10 + (byte - 'A');
  }
  if (byte >= 'a' && byte <= 'f') {
    return 10 + (byte - 'a');
  }
  return -1;
}

bool TryNarrowInt(std::int64_t value, int* out) {
  if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
    return false;
  }
  *out = static_cast<int>(value);
  return true;
}

bool TryNarrowUint32(std::uint64_t value, std::uint32_t* out) {
  if (value > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  *out = static_cast<std::uint32_t>(value);
  return true;
}

bool TryNarrowUint16(std::int64_t value, std::uint16_t* out) {
  if (value < 0 || value > std::numeric_limits<std::uint16_t>::max()) {
    return false;
  }
  *out = static_cast<std::uint16_t>(value);
  return true;
}

bool IsNonNegativeIntToken(const Expected<PdfToken, AiImportError>& tok) {
  return tok.has_value() && tok->kind == PdfToken::Kind::NumberInt && tok->intVal >= 0;
}

bool IsKeywordToken(const Expected<PdfToken, AiImportError>& tok, std::string_view expected) {
  return tok.has_value() && tok->kind == PdfToken::Kind::Keyword && tok->text == expected;
}

void SkipWhitespaceAndComments(std::span<const uint8_t> bytes, std::size_t* pos) {
  while (*pos < bytes.size()) {
    const uint8_t b = bytes[*pos];
    if (IsWhitespace(b)) {
      ++(*pos);
      continue;
    }
    if (b == '%') {
      ++(*pos);
      while (*pos < bytes.size() && bytes[*pos] != '\n' && bytes[*pos] != '\r') {
        ++(*pos);
      }
      continue;
    }
    break;
  }
}

std::optional<std::size_t> FindAscii(std::span<const uint8_t> haystack, std::string_view needle) {
  if (needle.empty() || haystack.size() < needle.size()) {
    return std::nullopt;
  }
  for (std::size_t i = 0u; i + needle.size() <= haystack.size(); ++i) {
    if (std::memcmp(haystack.data() + i, needle.data(), needle.size()) == 0) {
      return i;
    }
  }
  return std::nullopt;
}

Expected<void, AiImportError> AppendStringByte(std::string* out, uint8_t byte, std::size_t offset,
                                               const AiImportLimits& limits) {
  if (out->size() >= limits.maxStringBytes) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF string length exceeds limit", offset});
  }
  out->push_back(static_cast<char>(byte));
  return {};
}

uint8_t DecodeSimpleEscape(uint8_t esc) {
  switch (esc) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case 'b': return '\b';
    case 'f': return '\f';
    default: return esc;
  }
}

uint8_t ReadOctalTail(std::span<const uint8_t> bytes, std::size_t* pos, uint8_t first) {
  unsigned oct = static_cast<unsigned>(first - '0');
  for (int k = 0; k < 2 && *pos < bytes.size(); ++k) {
    const uint8_t d = bytes[*pos];
    if (d < '0' || d > '7') {
      break;
    }
    oct = (oct << 3u) | static_cast<unsigned>(d - '0');
    ++(*pos);
  }
  return static_cast<uint8_t>(oct & 0xFFu);
}

Expected<std::optional<uint8_t>, AiImportError> ReadStringEscape(std::span<const uint8_t> bytes,
                                                                 std::size_t* pos) {
  if (*pos >= bytes.size()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Unterminated escape in PDF string", *pos});
  }
  const uint8_t esc = bytes[(*pos)++];
  if (esc == '\r' || esc == '\n') {
    if (esc == '\r' && *pos < bytes.size() && bytes[*pos] == '\n') {
      ++(*pos);
    }
    return std::optional<uint8_t>{std::nullopt};
  }
  if (esc >= '0' && esc <= '7') {
    return std::optional<uint8_t>{ReadOctalTail(bytes, pos, esc)};
  }
  return std::optional<uint8_t>{DecodeSimpleEscape(esc)};
}

Expected<void, AiImportError> HandleLiteralStringByte(std::span<const uint8_t> bytes,
                                                      std::size_t* pos, uint8_t b,
                                                      std::size_t* parenDepth, std::string* out,
                                                      const AiImportLimits& limits, bool* done) {
  if (b == '(') {
    if (*parenDepth >= kMaxLiteralStringNesting) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "PDF literal string nesting exceeds limit", *pos});
    }
    ++(*parenDepth);
    return AppendStringByte(out, '(', *pos, limits);
  }
  if (b == ')') {
    --(*parenDepth);
    if (*parenDepth == 0u) {
      *done = true;
      return {};
    }
    return AppendStringByte(out, ')', *pos, limits);
  }
  if (b == '\\') {
    auto esc = ReadStringEscape(bytes, pos);
    if (!esc.has_value()) {
      return Unexpected(esc.error());
    }
    return esc->has_value() ? AppendStringByte(out, **esc, *pos, limits)
                            : Expected<void, AiImportError>{};
  }
  if (b == '\r') {
    if (*pos < bytes.size() && bytes[*pos] == '\n') {
      ++(*pos);
    }
    return AppendStringByte(out, '\n', *pos, limits);
  }
  return AppendStringByte(out, b, *pos, limits);
}

Expected<PdfToken, AiImportError> ReadLiteralString(std::span<const uint8_t> bytes,
                                                    std::size_t* pos, std::size_t startOffset,
                                                    const AiImportLimits& limits) {
  ++(*pos);
  std::string out;
  std::size_t parenDepth = 1u;
  while (*pos < bytes.size()) {
    const uint8_t b = bytes[(*pos)++];
    bool done = false;
    if (auto ok = HandleLiteralStringByte(bytes, pos, b, &parenDepth, &out, limits, &done); !ok) {
      return Unexpected(ok.error());
    }
    if (done) {
      return PdfToken{
          .kind = PdfToken::Kind::String, .text = std::move(out), .offset = startOffset};
    }
  }
  return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                  "Unterminated PDF literal string", startOffset});
}

Expected<PdfToken, AiImportError> ReadHexString(std::span<const uint8_t> bytes, std::size_t* pos,
                                                std::size_t startOffset,
                                                const AiImportLimits& limits) {
  ++(*pos);
  std::string out;
  bool haveHigh = false;
  uint8_t high = 0u;
  while (*pos < bytes.size()) {
    const uint8_t b = bytes[(*pos)++];
    if (IsWhitespace(b)) {
      continue;
    }
    if (b == '>') {
      if (haveHigh) {
        if (auto ok = AppendStringByte(&out, static_cast<uint8_t>(high << 4u), *pos, limits); !ok) {
          return Unexpected(ok.error());
        }
      }
      return PdfToken{
          .kind = PdfToken::Kind::String, .text = std::move(out), .offset = startOffset};
    }
    const int d = HexVal(b);
    if (d < 0) {
      return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                      "Invalid hex digit in PDF hex string", *pos - 1u});
    }
    if (!haveHigh) {
      high = static_cast<uint8_t>(d);
      haveHigh = true;
      continue;
    }
    const uint8_t combined = static_cast<uint8_t>((high << 4u) | static_cast<uint8_t>(d));
    if (auto ok = AppendStringByte(&out, combined, *pos, limits); !ok) {
      return Unexpected(ok.error());
    }
    haveHigh = false;
  }
  return Unexpected(
      AiImportError{AiImportErrorCode::MalformedPdf, "Unterminated PDF hex string", startOffset});
}

Expected<uint8_t, AiImportError> ReadNameEscape(std::span<const uint8_t> bytes, std::size_t* pos) {
  if (*pos + 1u >= bytes.size()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Truncated hex escape in PDF name", *pos});
  }
  const int hi = HexVal(bytes[*pos]);
  const int lo = HexVal(bytes[*pos + 1u]);
  if (hi < 0 || lo < 0) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid hex escape in PDF name", *pos});
  }
  *pos += 2u;
  return static_cast<uint8_t>((hi << 4) | lo);
}

Expected<PdfToken, AiImportError> ReadNameToken(std::span<const uint8_t> bytes, std::size_t* pos,
                                                std::size_t startOffset,
                                                const AiImportLimits& limits) {
  ++(*pos);
  std::string out;
  while (*pos < bytes.size() && !IsWhitespace(bytes[*pos]) && !IsDelimiter(bytes[*pos])) {
    uint8_t b = bytes[(*pos)++];
    if (b == '#') {
      auto decoded = ReadNameEscape(bytes, pos);
      if (!decoded) {
        return Unexpected(decoded.error());
      }
      b = *decoded;
    }
    if (out.size() >= limits.maxNameBytes) {
      return Unexpected(
          AiImportError{AiImportErrorCode::LimitExceeded, "PDF name length exceeds limit", *pos});
    }
    out.push_back(static_cast<char>(b));
  }
  return PdfToken{.kind = PdfToken::Kind::Name, .text = std::move(out), .offset = startOffset};
}

struct PdfDecimalState {
  bool sawDigit = false;
  bool sawDot = false;
  double intPart = 0.0;
  double fracInt = 0.0;
  int fracDigits = 0;
};

bool StepPdfDecimalChar(char ch, PdfDecimalState* state) {
  if (ch >= '0' && ch <= '9') {
    state->sawDigit = true;
    const double digit = static_cast<double>(ch - '0');
    if (!state->sawDot) {
      state->intPart = state->intPart * 10.0 + digit;
    } else if (state->fracDigits < 15) {
      state->fracInt = state->fracInt * 10.0 + digit;
      ++state->fracDigits;
    }
    return true;
  }
  if (ch == '.' && !state->sawDot) {
    state->sawDot = true;
    return true;
  }
  return false;
}

bool ParseAsciiDouble(std::string_view text, double* out) {
  if (text.empty()) {
    return false;
  }
  const bool negative = text[0] == '-';
  const std::size_t start = (text[0] == '+' || text[0] == '-') ? 1u : 0u;
  PdfDecimalState state;
  for (std::size_t i = start; i < text.size(); ++i) {
    if (!StepPdfDecimalChar(text[i], &state)) {
      return false;
    }
  }
  const double frac = state.fracDigits > 0 ? state.fracInt / std::pow(10.0, state.fracDigits) : 0.0;
  const double value = negative ? -(state.intPart + frac) : (state.intPart + frac);
  if (!state.sawDigit || !std::isfinite(value)) {
    return false;
  }
  *out = value;
  return true;
}

bool LooksLikeNumber(std::string_view text) {
  std::size_t i = (!text.empty() && (text[0] == '+' || text[0] == '-')) ? 1u : 0u;
  if (i >= text.size()) {
    return false;
  }
  bool sawDigit = false;
  bool sawDot = false;
  for (; i < text.size(); ++i) {
    const char ch = text[i];
    if (ch >= '0' && ch <= '9') {
      sawDigit = true;
    } else if (ch == '.' && !sawDot) {
      sawDot = true;
    } else {
      return false;
    }
  }
  return sawDigit;
}

Expected<PdfToken, AiImportError> ParseNumberToken(std::string_view word, std::size_t startOffset) {
  if (word.find('.') == std::string_view::npos) {
    std::string_view parseView = (!word.empty() && word.front() == '+') ? word.substr(1u) : word;
    std::int64_t intVal = 0;
    const auto [ptr, ec] =
        std::from_chars(parseView.data(), parseView.data() + parseView.size(), intVal);
    if (ec == std::errc{} && ptr == parseView.data() + parseView.size()) {
      return PdfToken{.kind = PdfToken::Kind::NumberInt, .intVal = intVal, .offset = startOffset};
    }
  }
  double realVal = 0.0;
  if (ParseAsciiDouble(word, &realVal)) {
    return PdfToken{.kind = PdfToken::Kind::NumberReal, .realVal = realVal, .offset = startOffset};
  }
  return Unexpected(
      AiImportError{AiImportErrorCode::MalformedPdf, "Invalid numeric token in PDF", startOffset});
}

Expected<PdfToken, AiImportError> ReadAngleDelimiter(std::span<const uint8_t> bytes,
                                                     std::size_t* pos, std::size_t startOffset,
                                                     const AiImportLimits& limits) {
  const uint8_t b = bytes[*pos];
  if (b == '<') {
    if (*pos + 1u < bytes.size() && bytes[*pos + 1u] == '<') {
      *pos += 2u;
      return PdfToken{.kind = PdfToken::Kind::DictStart, .offset = startOffset};
    }
    return ReadHexString(bytes, pos, startOffset, limits);
  }
  if (*pos + 1u < bytes.size() && bytes[*pos + 1u] == '>') {
    *pos += 2u;
    return PdfToken{.kind = PdfToken::Kind::DictEnd, .offset = startOffset};
  }
  ++(*pos);
  return PdfToken{.kind = PdfToken::Kind::Keyword, .text = ">", .offset = startOffset};
}

Expected<PdfToken, AiImportError> ReadSingleCharDelimiter(uint8_t b, std::size_t startOffset) {
  if (b == '[') {
    return PdfToken{.kind = PdfToken::Kind::ArrayStart, .offset = startOffset};
  }
  if (b == ']') {
    return PdfToken{.kind = PdfToken::Kind::ArrayEnd, .offset = startOffset};
  }
  if (b == '{' || b == '}') {
    return PdfToken{.kind = PdfToken::Kind::Keyword,
                    .text = std::string(1u, static_cast<char>(b)),
                    .offset = startOffset};
  }
  return Unexpected(
      AiImportError{AiImportErrorCode::MalformedPdf, "Unexpected ')' in PDF stream", startOffset});
}

Expected<PdfToken, AiImportError> ReadDelimiterToken(std::span<const uint8_t> bytes,
                                                     std::size_t* pos, std::size_t startOffset,
                                                     const AiImportLimits& limits) {
  const uint8_t b = bytes[*pos];
  if (b == '(') {
    return ReadLiteralString(bytes, pos, startOffset, limits);
  }
  if (b == '<' || b == '>') {
    return ReadAngleDelimiter(bytes, pos, startOffset, limits);
  }
  if (b == '/') {
    return ReadNameToken(bytes, pos, startOffset, limits);
  }
  ++(*pos);
  return ReadSingleCharDelimiter(b, startOffset);
}

bool IsValidStartXrefAt(std::span<const uint8_t> bytes, std::size_t i) {
  constexpr std::string_view kMarker = "startxref";
  if (std::memcmp(bytes.data() + i, kMarker.data(), kMarker.size()) != 0) {
    return false;
  }
  const bool validBefore = (i == 0u) || IsWhitespace(bytes[i - 1u]) || IsDelimiter(bytes[i - 1u]);
  const std::size_t after = i + kMarker.size();
  return validBefore && after < bytes.size() && IsWhitespace(bytes[after]);
}

std::optional<std::size_t> FindLastStartXref(std::span<const uint8_t> bytes) {
  constexpr std::string_view kMarker = "startxref";
  if (bytes.size() < kMarker.size()) {
    return std::nullopt;
  }
  const std::size_t start =
      bytes.size() > kStartXrefTailBytes ? bytes.size() - kStartXrefTailBytes : 0u;
  for (std::size_t i = bytes.size() - kMarker.size();; --i) {
    if (IsValidStartXrefAt(bytes, i)) {
      return i + kMarker.size();
    }
    if (i == start) {
      break;
    }
  }
  return std::nullopt;
}

std::optional<std::uint64_t> ReadBigEndianUint(std::span<const uint8_t> data, std::size_t offset,
                                               std::size_t width) {
  if (width > kMaxXrefFieldWidth || offset > data.size() || width > data.size() - offset) {
    return std::nullopt;
  }
  std::uint64_t result = 0u;
  for (std::size_t i = 0u; i < width; ++i) {
    result = (result << 8u) | static_cast<std::uint64_t>(data[offset + i]);
  }
  return result;
}

Expected<void, AiImportError> ReadOptionalPredictorInt(const PdfDocument& doc, const PdfDict& dict,
                                                       std::string_view key, int* out) {
  const PdfValue* v = dict.find(key);
  if (v == nullptr) {
    return {};
  }
  auto resolved = doc.resolve(*v);
  if (!resolved) {
    return Unexpected(resolved.error());
  }
  int narrowed = 0;
  if (resolved->asInt().has_value() && TryNarrowInt(*resolved->asInt(), &narrowed)) {
    *out = narrowed;
  }
  return {};
}

Expected<PredictorParams, AiImportError> ParsePredictorParams(const PdfDocument& doc,
                                                              const PdfDict& dict) {
  PredictorParams params;
  const std::pair<std::string_view, int*> kFields[] = {
      {"Predictor", &params.predictor},
      {"Colors", &params.colors},
      {"BitsPerComponent", &params.bitsPerComponent},
      {"Columns", &params.columns},
      {"EarlyChange", &params.earlyChange},
  };
  for (const auto& [key, out] : kFields) {
    if (auto ok = ReadOptionalPredictorInt(doc, dict, key, out); !ok) {
      return Unexpected(ok.error());
    }
  }
  return params;
}

bool ValidatePdfRect(const double coords[4], PdfRect* out) {
  const double llx = std::min(coords[0], coords[2]);
  const double lly = std::min(coords[1], coords[3]);
  const double urx = std::max(coords[0], coords[2]);
  const double ury = std::max(coords[1], coords[3]);
  const double width = urx - llx;
  const double height = ury - lly;
  if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0) {
    return false;
  }
  *out = PdfRect{.llx = llx, .lly = lly, .urx = urx, .ury = ury};
  return true;
}

std::optional<PdfRect> ParseRectValue(const PdfDocument& doc, const PdfValue* value) {
  if (value == nullptr) {
    return std::nullopt;
  }
  auto resolved = doc.resolve(*value);
  const PdfArray* arr = resolved ? resolved->asArray() : nullptr;
  if (arr == nullptr || arr->items.size() != 4u) {
    return std::nullopt;
  }
  double coords[4]{};
  for (std::size_t i = 0u; i < 4u; ++i) {
    auto item = doc.resolve(arr->items[i]);
    if (!item || !item->asDouble() || !std::isfinite(*item->asDouble())) {
      return std::nullopt;
    }
    coords[i] = *item->asDouble();
  }
  PdfRect rect;
  return ValidatePdfRect(coords, &rect) ? std::make_optional(rect) : std::nullopt;
}

PdfRect IntersectRects(const PdfRect& a, const PdfRect& b) {
  const double llx = std::max(a.llx, b.llx);
  const double lly = std::max(a.lly, b.lly);
  const double urx = std::min(a.urx, b.urx);
  const double ury = std::min(a.ury, b.ury);
  if (urx <= llx || ury <= lly) {
    return a;
  }
  return PdfRect{.llx = llx, .lly = lly, .urx = urx, .ury = ury};
}

void MergeDictEntries(PdfDict* dst, const PdfDict& overlay) {
  dst->entries.reserve(dst->entries.size() + overlay.entries.size());
  std::unordered_map<std::string_view, std::size_t> indexByKey;
  indexByKey.reserve(dst->entries.size() + overlay.entries.size());
  for (std::size_t i = 0u; i < dst->entries.size(); ++i) {
    indexByKey[dst->entries[i].first] = i;
  }
  for (const auto& [key, val] : overlay.entries) {
    if (auto it = indexByKey.find(key); it != indexByKey.end()) {
      dst->entries[it->second].second = val;
    } else {
      indexByKey[key] = dst->entries.size();
      dst->entries.emplace_back(key, val);
    }
  }
}

void MergeResources(const PdfDocument& doc, PdfDict* dst, const PdfDict& overlay) {
  dst->entries.reserve(dst->entries.size() + overlay.entries.size());
  std::unordered_map<std::string_view, std::size_t> indexByKey;
  indexByKey.reserve(dst->entries.size() + overlay.entries.size());
  for (std::size_t i = 0u; i < dst->entries.size(); ++i) {
    indexByKey[dst->entries[i].first] = i;
  }
  for (const auto& [key, val] : overlay.entries) {
    auto it = indexByKey.find(key);
    if (it == indexByKey.end()) {
      indexByKey[key] = dst->entries.size();
      dst->entries.emplace_back(key, val);
      continue;
    }
    auto resolvedOverlay = doc.resolveDict(val);
    auto resolvedExisting = doc.resolveDict(dst->entries[it->second].second);
    if (resolvedOverlay && *resolvedOverlay != nullptr && resolvedExisting &&
        *resolvedExisting != nullptr) {
      PdfDict merged = **resolvedExisting;
      MergeDictEntries(&merged, **resolvedOverlay);
      dst->entries[it->second].second = PdfValue{.data = std::move(merged)};
    } else {
      dst->entries[it->second].second = val;
    }
  }
}

int NormalizeRotate(std::int64_t deg) {
  std::int64_t norm = deg % 360;
  if (norm < 0) {
    norm += 360;
  }
  return (norm == 90 || norm == 180 || norm == 270) ? static_cast<int>(norm) : 0;
}

Expected<void, AiImportError> ParseFilterNameList(const PdfDocument& doc, const PdfValue& val,
                                                  std::vector<StreamFilterSpec>* filters) {
  auto resolved = doc.resolve(val);
  if (!resolved) {
    return Unexpected(resolved.error());
  }
  if (resolved->isNull()) {
    return {};
  }
  if (const std::string* name = resolved->asName()) {
    filters->push_back(StreamFilterSpec{.name = *name});
    return {};
  }
  const PdfArray* arr = resolved->asArray();
  if (arr == nullptr) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "PDF stream /Filter must be a name or array", 0u});
  }
  if (arr->items.size() > doc.limits().maxFilterChainLength) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF stream filter chain exceeds limit", 0u});
  }
  for (const PdfValue& item : arr->items) {
    auto r = doc.resolve(item);
    if (!r || r->asName() == nullptr) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Invalid entry in /Filter array", 0u});
    }
    filters->push_back(StreamFilterSpec{.name = *r->asName()});
  }
  return {};
}

Expected<void, AiImportError> ParseDecodeParms(const PdfDocument& doc, const PdfValue& val,
                                               std::vector<StreamFilterSpec>* filters) {
  auto resolved = doc.resolve(val);
  if (!resolved) {
    return Unexpected(resolved.error());
  }
  if (const PdfDict* single = resolved->asDict()) {
    auto params = ParsePredictorParams(doc, *single);
    if (!params) {
      return Unexpected(params.error());
    }
    (*filters)[0].params = *params;
    return {};
  }
  const PdfArray* arr = resolved->asArray();
  if (arr == nullptr) {
    return {};
  }
  const std::size_t n = std::min(arr->items.size(), filters->size());
  for (std::size_t i = 0u; i < n; ++i) {
    auto r = doc.resolve(arr->items[i]);
    if (r && r->asDict() != nullptr) {
      auto params = ParsePredictorParams(doc, *r->asDict());
      if (!params) {
        return Unexpected(params.error());
      }
      (*filters)[i].params = *params;
    }
  }
  return {};
}

Expected<std::optional<std::size_t>, AiImportError> ParseTrailerOffset(const PdfDict& trailer,
                                                                       std::string_view key,
                                                                       std::size_t fileSize) {
  const PdfValue* val = trailer.find(key);
  if (val == nullptr || val->isNull()) {
    return std::optional<std::size_t>{std::nullopt};
  }
  const auto intVal = val->asInt();
  if (!intVal || *intVal < 0 || static_cast<std::uint64_t>(*intVal) >= fileSize) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid xref offset in trailer", 0u});
  }
  return std::optional<std::size_t>{static_cast<std::size_t>(*intVal)};
}

Expected<void, AiImportError> ReadHeaderCheck(std::span<const uint8_t> bytes,
                                              const AiImportLimits& limits) {
  if (bytes.empty()) {
    return Unexpected(AiImportError{AiImportErrorCode::EmptyInput, "Input file is empty", 0u});
  }
  if (bytes.size() > limits.maxInputBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::InputTooLarge,
                                    "Input file exceeds maximum allowed size", 0u});
  }
  const std::span<const uint8_t> header =
      bytes.subspan(0u, std::min(bytes.size(), kHeaderScanBytes));
  const std::optional<std::size_t> psPos = FindAscii(header, "%!PS");
  const std::optional<std::size_t> pdfPos = FindAscii(header, "%PDF-");
  if (psPos.has_value() && (!pdfPos.has_value() || *psPos < *pdfPos)) {
    return Unexpected(AiImportError{
        AiImportErrorCode::LegacyPostScriptUnsupported,
        "Legacy pre-PDF PostScript .ai files are not supported; re-save with PDF compatibility "
        "enabled.",
        0u});
  }
  if (!pdfPos.has_value()) {
    return Unexpected(AiImportError{
        AiImportErrorCode::NotPdfCompatible,
        "File does not contain a PDF header; only PDF-compatible .ai files are supported.", 0u});
  }
  return {};
}

Expected<void, AiImportError> ParseXrefStreamWidths(const PdfDict& dict, std::size_t w[3],
                                                    std::size_t* entrySize, std::size_t offset) {
  const PdfValue* wVal = dict.find("W");
  const PdfArray* arr = wVal != nullptr ? wVal->asArray() : nullptr;
  if (arr == nullptr || arr->items.size() != 3u) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "XRef stream missing valid /W array", offset});
  }
  *entrySize = 0u;
  for (std::size_t i = 0u; i < 3u; ++i) {
    const auto wi = arr->items[i].asInt();
    if (!wi || *wi < 0 || static_cast<std::size_t>(*wi) > kMaxXrefFieldWidth) {
      return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                      "Invalid /W field width in XRef stream", offset});
    }
    w[i] = static_cast<std::size_t>(*wi);
    *entrySize += w[i];
  }
  if (*entrySize == 0u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "XRef stream entry width is zero", offset});
  }
  return {};
}

Expected<std::pair<std::uint64_t, std::uint64_t>, AiImportError> ReadXrefIndexPair(
    const PdfArray& arr, std::size_t i, std::size_t offset) {
  const auto start = arr.items[i].asInt();
  const auto count = arr.items[i + 1u].asInt();
  if (!start || !count || *start < 0 || *count < 0) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid /Index range in XRef stream", offset});
  }
  return std::make_pair(static_cast<std::uint64_t>(*start), static_cast<std::uint64_t>(*count));
}

Expected<std::vector<std::pair<std::uint64_t, std::uint64_t>>, AiImportError> ParseXrefStreamRanges(
    const PdfDict& dict, std::size_t offset) {
  const PdfValue* sizeVal = dict.find("Size");
  if (sizeVal == nullptr || !sizeVal->asInt() || *sizeVal->asInt() < 0) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "XRef stream missing valid /Size", offset});
  }
  std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
  const PdfValue* indexVal = dict.find("Index");
  if (indexVal == nullptr) {
    ranges.emplace_back(0u, static_cast<std::uint64_t>(*sizeVal->asInt()));
    return ranges;
  }
  const PdfArray* arr = indexVal->asArray();
  if (arr == nullptr || arr->items.size() % 2u != 0u) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid /Index array in XRef stream", offset});
  }
  for (std::size_t i = 0u; i < arr->items.size(); i += 2u) {
    auto pair = ReadXrefIndexPair(*arr, i, offset);
    if (!pair) {
      return Unexpected(pair.error());
    }
    ranges.push_back(*pair);
  }
  return ranges;
}

Expected<PdfValue, AiImportError> ParsePdfArrayAt(std::span<const uint8_t> bytes, std::size_t* pos,
                                                  std::size_t startOffset,
                                                  const AiImportLimits& limits, std::size_t depth) {
  PdfArray array;
  while (true) {
    const std::size_t saved = *pos;
    auto next = ReadNextPdfToken(bytes, pos, limits);
    if (!next) {
      return Unexpected(next.error());
    }
    if (next->kind == PdfToken::Kind::ArrayEnd) {
      return PdfValue{.data = std::move(array)};
    }
    if (next->kind == PdfToken::Kind::Eof) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Unterminated PDF array", startOffset});
    }
    if (array.items.size() >= limits.maxArrayElements) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "PDF array exceeds element limit", next->offset});
    }
    *pos = saved;
    auto item = ParsePdfValueAt(bytes, pos, limits, depth + 1u);
    if (!item) {
      return item;
    }
    array.items.push_back(std::move(*item));
  }
}

Expected<PdfValue, AiImportError> ParsePdfDictAt(std::span<const uint8_t> bytes, std::size_t* pos,
                                                 const AiImportLimits& limits, std::size_t depth) {
  PdfDict dict;
  while (true) {
    auto keyTok = ReadNextPdfToken(bytes, pos, limits);
    if (!keyTok) {
      return Unexpected(keyTok.error());
    }
    if (keyTok->kind == PdfToken::Kind::DictEnd) {
      return PdfValue{.data = std::move(dict)};
    }
    if (keyTok->kind != PdfToken::Kind::Name) {
      return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                      "Expected PDF dictionary key name", keyTok->offset});
    }
    if (dict.entries.size() >= limits.maxDictEntries) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "PDF dictionary exceeds entry limit", keyTok->offset});
    }
    auto val = ParsePdfValueAt(bytes, pos, limits, depth + 1u);
    if (!val) {
      return val;
    }
    dict.entries.emplace_back(std::move(keyTok->text), std::move(*val));
  }
}

Expected<PdfValue, AiImportError> ParseIntOrRef(std::int64_t intVal, std::span<const uint8_t> bytes,
                                                std::size_t* pos, const AiImportLimits& limits) {
  std::uint32_t objNum = 0u;
  if (intVal >= 0 && TryNarrowUint32(static_cast<std::uint64_t>(intVal), &objNum)) {
    const std::size_t saved = *pos;
    auto genTok = ReadNextPdfToken(bytes, pos, limits);
    std::uint16_t gen = 0u;
    if (IsNonNegativeIntToken(genTok) && TryNarrowUint16(genTok->intVal, &gen)) {
      if (IsKeywordToken(ReadNextPdfToken(bytes, pos, limits), "R")) {
        return PdfValue{.data = PdfRef{.objNum = objNum, .gen = gen}};
      }
    }
    *pos = saved;
  }
  return PdfValue{.data = intVal};
}

Expected<PdfValue, AiImportError> ParseKeywordValue(std::string_view text, std::size_t offset) {
  if (text == "true") {
    return PdfValue{.data = true};
  }
  if (text == "false") {
    return PdfValue{.data = false};
  }
  if (text == "null") {
    return PdfValue{.data = PdfNull{}};
  }
  return Unexpected(
      AiImportError{AiImportErrorCode::MalformedPdf, "Unexpected PDF keyword", offset});
}

Expected<PdfValue, AiImportError> ParseTokenValue(PdfToken* token, std::span<const uint8_t> bytes,
                                                  std::size_t* pos, const AiImportLimits& limits,
                                                  std::size_t depth) {
  if (token->kind == PdfToken::Kind::NumberInt) {
    return ParseIntOrRef(token->intVal, bytes, pos, limits);
  }
  if (token->kind == PdfToken::Kind::NumberReal) {
    return PdfValue{.data = token->realVal};
  }
  if (token->kind == PdfToken::Kind::Name) {
    return PdfValue{.data = PdfName{.value = std::move(token->text)}};
  }
  if (token->kind == PdfToken::Kind::String) {
    return PdfValue{.data = PdfString{.value = std::move(token->text)}};
  }
  if (token->kind == PdfToken::Kind::Keyword) {
    return ParseKeywordValue(token->text, token->offset);
  }
  if (token->kind == PdfToken::Kind::ArrayStart) {
    return ParsePdfArrayAt(bytes, pos, token->offset, limits, depth);
  }
  if (token->kind == PdfToken::Kind::DictStart) {
    return ParsePdfDictAt(bytes, pos, limits, depth);
  }
  return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                  "Unexpected delimiter or end of PDF input", token->offset});
}

void AdvancePastStreamEol(std::span<const uint8_t> bytes, std::size_t* pos, bool* ok) {
  if (*pos < bytes.size() && bytes[*pos] == '\r') {
    ++(*pos);
    if (*pos < bytes.size() && bytes[*pos] == '\n') {
      ++(*pos);
    }
    *ok = true;
    return;
  }
  if (*pos < bytes.size() && bytes[*pos] == '\n') {
    ++(*pos);
    *ok = true;
    return;
  }
  *ok = false;
}

bool ValidateObjectStreamBounds(const PdfDict& dict, const AiImportLimits& limits,
                                std::size_t loadedCount, std::size_t* countOut,
                                std::size_t* firstOut) {
  const PdfValue* nVal = dict.find("N");
  const PdfValue* firstVal = dict.find("First");
  if (!nVal || !nVal->asInt() || *nVal->asInt() < 0 || !firstVal || !firstVal->asInt() ||
      *firstVal->asInt() < 0) {
    return false;
  }
  const std::size_t count = static_cast<std::size_t>(*nVal->asInt());
  if (count > limits.maxObjectStreamObjects ||
      loadedCount > limits.maxObjectStreamObjects - count) {
    return false;
  }
  *countOut = count;
  *firstOut = static_cast<std::size_t>(*firstVal->asInt());
  return true;
}

Expected<std::vector<std::pair<std::uint32_t, std::size_t>>, AiImportError> ParseObjStmIndex(
    std::span<const uint8_t> decoded, std::size_t count, std::size_t first,
    const AiImportLimits& limits) {
  std::size_t headerPos = 0u;
  std::unordered_set<std::uint32_t> seenObjNums;
  std::vector<std::pair<std::uint32_t, std::size_t>> entries;
  entries.reserve(count);
  for (std::size_t i = 0u; i < count; ++i) {
    auto objTok = ReadNextPdfToken(decoded, &headerPos, limits);
    auto offTok = ReadNextPdfToken(decoded, &headerPos, limits);
    std::uint32_t memberNum = 0u;
    if (!IsNonNegativeIntToken(objTok) ||
        !TryNarrowUint32(static_cast<std::uint64_t>(objTok->intVal), &memberNum) ||
        !IsNonNegativeIntToken(offTok) || headerPos > first ||
        static_cast<std::size_t>(offTok->intVal) >= decoded.size() - first) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Malformed /ObjStm index table", 0u});
    }
    if (seenObjNums.insert(memberNum).second) {
      entries.emplace_back(memberNum, first + static_cast<std::size_t>(offTok->intVal));
    }
  }
  return entries;
}

struct NodeGuard {
  std::unordered_set<std::uint32_t>* set;
  std::uint32_t key;
  ~NodeGuard() {
    if (key != 0u) {
      set->erase(key);
    }
  }
};

struct ActiveLoadGuard {
  std::unordered_set<std::uint32_t>* active = nullptr;
  std::size_t* depth = nullptr;
  std::uint32_t id = 0u;
  ActiveLoadGuard() = default;
  ActiveLoadGuard(const ActiveLoadGuard&) = delete;
  ActiveLoadGuard& operator=(const ActiveLoadGuard&) = delete;
  ActiveLoadGuard(ActiveLoadGuard&& other) noexcept
      : active(other.active), depth(other.depth), id(other.id) {
    other.active = nullptr;
    other.depth = nullptr;
    other.id = 0u;
  }
  ActiveLoadGuard& operator=(ActiveLoadGuard&&) = delete;
  ~ActiveLoadGuard() {
    if (depth != nullptr) {
      --(*depth);
    }
    if (active != nullptr && id != 0u) {
      active->erase(id);
    }
  }
};

Expected<ActiveLoadGuard, AiImportError> EnterActiveObjectLoad(
    std::unordered_set<std::uint32_t>* active, std::size_t* depth, std::uint32_t objNum,
    std::size_t maxDepth, std::size_t offset) {
  if (*depth >= maxDepth) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Indirect object loading depth exceeds limit", offset});
  }
  if (objNum != 0u && !active->insert(objNum).second) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Cyclic indirect object dependency detected", offset});
  }
  ++(*depth);
  ActiveLoadGuard guard;
  guard.active = active;
  guard.depth = depth;
  guard.id = objNum;
  return guard;
}

}  // namespace

const PdfValue* PdfDict::find(std::string_view key) const UTILS_LIFETIME_BOUND {
  for (std::size_t i = entries.size(); i > 0u; --i) {
    if (entries[i - 1u].first == key) {
      return &entries[i - 1u].second;
    }
  }
  return nullptr;
}

std::optional<bool> PdfValue::asBool() const {
  const bool* v = std::get_if<bool>(&data);
  return v != nullptr ? std::make_optional(*v) : std::nullopt;
}

std::optional<std::int64_t> PdfValue::asInt() const {
  const std::int64_t* v = std::get_if<std::int64_t>(&data);
  return v != nullptr ? std::make_optional(*v) : std::nullopt;
}

std::optional<double> PdfValue::asDouble() const {
  if (const std::int64_t* v = std::get_if<std::int64_t>(&data)) {
    return static_cast<double>(*v);
  }
  const double* v = std::get_if<double>(&data);
  return v != nullptr ? std::make_optional(*v) : std::nullopt;
}

const std::string* PdfValue::asName() const UTILS_LIFETIME_BOUND {
  const PdfName* v = std::get_if<PdfName>(&data);
  return v != nullptr ? &v->value : nullptr;
}

const std::string* PdfValue::asString() const UTILS_LIFETIME_BOUND {
  const PdfString* v = std::get_if<PdfString>(&data);
  return v != nullptr ? &v->value : nullptr;
}

const PdfRef* PdfValue::asRef() const UTILS_LIFETIME_BOUND {
  return std::get_if<PdfRef>(&data);
}

const PdfArray* PdfValue::asArray() const UTILS_LIFETIME_BOUND {
  return std::get_if<PdfArray>(&data);
}

const PdfDict* PdfValue::asDict() const UTILS_LIFETIME_BOUND {
  return std::get_if<PdfDict>(&data);
}

Expected<PdfToken, AiImportError> ReadNextPdfToken(std::span<const uint8_t> bytes, std::size_t* pos,
                                                   const AiImportLimits& limits) {
  SkipWhitespaceAndComments(bytes, pos);
  if (*pos >= bytes.size()) {
    return PdfToken{.kind = PdfToken::Kind::Eof, .offset = *pos};
  }
  const std::size_t startOffset = *pos;
  if (IsDelimiter(bytes[*pos])) {
    return ReadDelimiterToken(bytes, pos, startOffset, limits);
  }
  std::string word;
  while (*pos < bytes.size() && !IsWhitespace(bytes[*pos]) && !IsDelimiter(bytes[*pos])) {
    if (word.size() >= limits.maxNameBytes) {
      return Unexpected(
          AiImportError{AiImportErrorCode::LimitExceeded, "PDF token length exceeds limit", *pos});
    }
    word.push_back(static_cast<char>(bytes[(*pos)++]));
  }
  if (LooksLikeNumber(word)) {
    return ParseNumberToken(word, startOffset);
  }
  return PdfToken{.kind = PdfToken::Kind::Keyword, .text = std::move(word), .offset = startOffset};
}

Expected<PdfValue, AiImportError> ParsePdfValueAt(std::span<const uint8_t> bytes, std::size_t* pos,
                                                  const AiImportLimits& limits, std::size_t depth) {
  if (depth > limits.maxNestingDepth) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF object nesting exceeds limit", *pos});
  }
  auto token = ReadNextPdfToken(bytes, pos, limits);
  if (!token) {
    return Unexpected(token.error());
  }
  return ParseTokenValue(&*token, bytes, pos, limits, depth);
}

PdfDocument::PdfDocument(std::span<const uint8_t> bytes, AiImportLimits limits)
    : bytes_(bytes), limits_(std::move(limits)) {}

Expected<PdfDocument, AiImportError> PdfDocument::Parse(std::span<const uint8_t> bytes,
                                                        const AiImportLimits& limits) {
  if (auto ok = ReadHeaderCheck(bytes, limits); !ok) {
    return Unexpected(ok.error());
  }
  const std::optional<std::size_t> startXrefPos = FindLastStartXref(bytes);
  if (!startXrefPos.has_value()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Missing startxref marker", bytes.size()});
  }
  std::size_t pos = *startXrefPos;
  auto offsetTok = ReadNextPdfToken(bytes, &pos, limits);
  if (!IsNonNegativeIntToken(offsetTok) ||
      static_cast<std::uint64_t>(offsetTok->intVal) >= bytes.size()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid startxref offset", *startXrefPos});
  }
  PdfDocument doc(bytes, limits);
  if (auto ok = doc.loadXrefChain(static_cast<std::size_t>(offsetTok->intVal)); !ok) {
    return Unexpected(ok.error());
  }
  if (doc.rootValue_.isNull()) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "PDF trailer is missing /Root catalog reference", 0u});
  }
  return doc;
}

Expected<void, AiImportError> PdfDocument::parseTrailerDict(
    const PdfDict& trailer, std::optional<std::size_t>* prevOffset,
    std::optional<std::size_t>* hybridXrefStmOffset) {
  if (const PdfValue* encrypt = trailer.find("Encrypt"); encrypt != nullptr && !encrypt->isNull()) {
    return Unexpected(AiImportError{AiImportErrorCode::EncryptedPdfUnsupported,
                                    "Encrypted PDF/.ai files are not supported.", 0u});
  }
  if (rootValue_.isNull()) {
    if (const PdfValue* root = trailer.find("Root"); root != nullptr && !root->isNull()) {
      rootValue_ = *root;
    }
  }
  auto prev = ParseTrailerOffset(trailer, "Prev", bytes_.size());
  if (!prev.has_value()) {
    return Unexpected(prev.error());
  }
  *prevOffset = *prev;
  if (hybridXrefStmOffset != nullptr) {
    auto stm = ParseTrailerOffset(trailer, "XRefStm", bytes_.size());
    if (!stm.has_value()) {
      return Unexpected(stm.error());
    }
    *hybridXrefStmOffset = *stm;
  }
  return {};
}

Expected<std::pair<std::uint64_t, std::uint32_t>, AiImportError> ParseClassicEntryTokens(
    std::span<const uint8_t> bytes, std::size_t* pos, const AiImportLimits& limits,
    bool* isInUseOut) {
  auto offTok = ReadNextPdfToken(bytes, pos, limits);
  auto genTok = ReadNextPdfToken(bytes, pos, limits);
  auto flagTok = ReadNextPdfToken(bytes, pos, limits);
  std::uint16_t gen = 0u;
  const bool validFlag = IsKeywordToken(flagTok, "n") || IsKeywordToken(flagTok, "f");
  if (!IsNonNegativeIntToken(offTok) || !IsNonNegativeIntToken(genTok) ||
      !TryNarrowUint16(genTok->intVal, &gen) || !validFlag) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Malformed classic xref entry", *pos});
  }
  *isInUseOut = flagTok->text == "n";
  return std::make_pair(static_cast<std::uint64_t>(offTok->intVal),
                        static_cast<std::uint32_t>(gen));
}

Expected<void, AiImportError> PdfDocument::parseClassicSubsection(
    std::size_t* pos, std::uint64_t firstObj, std::uint64_t count,
    std::unordered_set<std::uint32_t>* classicFreePlaceholders) {
  if (count > limits_.maxXrefEntries || xref_.size() + count > limits_.maxXrefEntries) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF xref table exceeds entry limit", *pos});
  }
  for (std::uint64_t i = 0u; i < count; ++i) {
    std::uint32_t objNum = 0u;
    bool isInUse = false;
    auto entry = ParseClassicEntryTokens(bytes_, pos, limits_, &isInUse);
    if (!TryNarrowUint32(firstObj + i, &objNum) || !entry) {
      return Unexpected(!entry ? entry.error()
                               : AiImportError{AiImportErrorCode::MalformedPdf,
                                               "Object number overflow in xref", *pos});
    }
    if (xref_.find(objNum) != xref_.end()) {
      continue;
    }
    xref_.emplace(objNum,
                  XrefEntry{.type = isInUse ? XrefEntry::Type::Uncompressed : XrefEntry::Type::Free,
                            .field1 = entry->first,
                            .field2 = entry->second});
    if (!isInUse && classicFreePlaceholders != nullptr) {
      classicFreePlaceholders->insert(objNum);
    }
  }
  return {};
}

Expected<void, AiImportError> PdfDocument::parseClassicXref(
    std::size_t offset, std::optional<std::size_t>* prevOffset,
    std::optional<std::size_t>* hybridXrefStmOffset,
    std::unordered_set<std::uint32_t>* classicFreePlaceholders) {
  std::size_t pos = offset;
  if (!IsKeywordToken(ReadNextPdfToken(bytes_, &pos, limits_), "xref")) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Expected 'xref' keyword", offset});
  }
  while (true) {
    auto tok = ReadNextPdfToken(bytes_, &pos, limits_);
    if (IsKeywordToken(tok, "trailer")) {
      break;
    }
    auto countTok = ReadNextPdfToken(bytes_, &pos, limits_);
    if (!IsNonNegativeIntToken(tok) || !IsNonNegativeIntToken(countTok)) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Invalid xref subsection header", offset});
    }
    if (auto ok = parseClassicSubsection(&pos, static_cast<std::uint64_t>(tok->intVal),
                                         static_cast<std::uint64_t>(countTok->intVal),
                                         classicFreePlaceholders);
        !ok) {
      return ok;
    }
  }
  auto trailerVal = ParsePdfValueAt(bytes_, &pos, limits_);
  if (!trailerVal || trailerVal->asDict() == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid PDF trailer dictionary", pos});
  }
  return parseTrailerDict(*trailerVal->asDict(), prevOffset, hybridXrefStmOffset);
}

Expected<std::tuple<std::uint64_t, std::uint64_t, std::uint32_t>, AiImportError>
ReadXrefStreamFields(std::span<const uint8_t> decoded, std::size_t dataPos, const std::size_t w[3],
                     std::size_t offset) {
  const std::uint64_t type = w[0] == 0u ? 1u : *ReadBigEndianUint(decoded, dataPos, w[0]);
  const std::uint64_t field1 = w[1] == 0u ? 0u : *ReadBigEndianUint(decoded, dataPos + w[0], w[1]);
  std::uint32_t field2Narrow = 0u;
  if (!TryNarrowUint32(w[2] == 0u ? 0u : *ReadBigEndianUint(decoded, dataPos + w[0] + w[1], w[2]),
                       &field2Narrow)) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "XRef field2 overflow", offset});
  }
  return std::make_tuple(type, field1, field2Narrow);
}

bool CanWriteXrefEntry(bool isNew, std::uint32_t objNum,
                       const std::unordered_set<std::uint32_t>* hybridReplaceableFree) {
  // SPEC: Hybrid trailers place free placeholders in the classic table for /XRefStm entries.
  return isNew || (hybridReplaceableFree != nullptr && hybridReplaceableFree->count(objNum) > 0u);
}

Expected<void, AiImportError> PdfDocument::applyXrefStreamEntry(
    std::uint32_t objNum, std::span<const uint8_t> entryData, const std::size_t w[3],
    std::size_t offset, const std::unordered_set<std::uint32_t>* hybridReplaceableFree) {
  const bool isNew = xref_.find(objNum) == xref_.end();
  if (!CanWriteXrefEntry(isNew, objNum, hybridReplaceableFree)) {
    return {};
  }
  if (isNew && xref_.size() >= limits_.maxXrefEntries) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "XRef stream exceeds entry limit", offset});
  }
  auto fields = ReadXrefStreamFields(entryData, 0u, w, offset);
  if (!fields) {
    return Unexpected(fields.error());
  }
  const auto [type, field1, field2] = *fields;
  if (type == 0u && isNew) {
    xref_.emplace(objNum, XrefEntry{.type = XrefEntry::Type::Free});
  } else if (type == 1u || type == 2u) {
    xref_.insert_or_assign(objNum, XrefEntry{.type = type == 1u ? XrefEntry::Type::Uncompressed
                                                                : XrefEntry::Type::Compressed,
                                             .field1 = field1,
                                             .field2 = field2});
  }
  return {};
}

Expected<void, AiImportError> PdfDocument::parseXrefStreamRange(
    std::span<const uint8_t> decoded, const std::size_t w[3], std::size_t entrySize,
    std::uint64_t firstObj, std::uint64_t count, std::size_t offset,
    const std::unordered_set<std::uint32_t>* hybridReplaceableFree) {
  if (count > limits_.maxXrefEntries) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "XRef stream exceeds entry limit", offset});
  }
  for (std::uint64_t i = 0u; i < count; ++i) {
    std::uint32_t objNum = 0u;
    if (!TryNarrowUint32(firstObj + i, &objNum)) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Object number overflow in XRef", offset});
    }
    const std::span<const uint8_t> entryData(
        decoded.data() + static_cast<std::size_t>(i) * entrySize, entrySize);
    if (auto ok = applyXrefStreamEntry(objNum, entryData, w, offset, hybridReplaceableFree); !ok) {
      return ok;
    }
  }
  return {};
}

Expected<void, AiImportError> PdfDocument::applyXrefStreamRanges(
    std::span<const uint8_t> decoded,
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges, const std::size_t w[3],
    std::size_t entrySize, std::size_t offset,
    const std::unordered_set<std::uint32_t>* hybridReplaceableFree) {
  std::size_t sliceOffset = 0u;
  for (const auto& [firstObj, count] : ranges) {
    if (count > decoded.size() / entrySize || sliceOffset > decoded.size() - count * entrySize) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Truncated XRef stream data", offset});
    }
    const std::span<const uint8_t> chunk(decoded.data() + sliceOffset,
                                         static_cast<std::size_t>(count) * entrySize);
    if (auto ok = parseXrefStreamRange(chunk, w, entrySize, firstObj, count, offset,
                                       hybridReplaceableFree);
        !ok) {
      return ok;
    }
    sliceOffset += chunk.size();
  }
  return {};
}

bool HasNameEntry(const PdfDict& dict, std::string_view key, std::string_view expected) {
  const PdfValue* val = dict.find(key);
  return val != nullptr && val->asName() != nullptr && *val->asName() == expected;
}

Expected<void, AiImportError> PdfDocument::parseXrefStream(
    std::size_t offset, std::optional<std::size_t>* prevOffset,
    const std::unordered_set<std::uint32_t>* hybridReplaceableFree) {
  auto objRes = parseIndirectObjectAt(offset, 0u);
  if (!objRes) {
    return Unexpected(objRes.error());
  }
  if (!(*objRes)->stream.has_value()) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Expected stream object at xref stream offset", offset});
  }
  const PdfDict& dict = (*objRes)->stream->dict;
  if (!HasNameEntry(dict, "Type", "XRef")) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "XRef stream missing /Type /XRef", offset});
  }
  std::size_t w[3]{};
  std::size_t entrySize = 0u;
  if (auto ok = parseTrailerDict(dict, prevOffset, nullptr); !ok) {
    return ok;
  }
  if (auto ok = ParseXrefStreamWidths(dict, w, &entrySize, offset); !ok) {
    return ok;
  }
  auto ranges = ParseXrefStreamRanges(dict, offset);
  if (!ranges) {
    return Unexpected(ranges.error());
  }
  auto decoded = decodeStream(*(*objRes)->stream);
  if (!decoded) {
    return Unexpected(decoded.error());
  }
  return applyXrefStreamRanges(*decoded, *ranges, w, entrySize, offset, hybridReplaceableFree);
}

Expected<void, AiImportError> PdfDocument::loadXrefChain(std::size_t startOffset) {
  std::unordered_set<std::size_t> visited;
  std::optional<std::size_t> current = startOffset;
  std::size_t depth = 0u;
  while (current.has_value()) {
    if (depth >= limits_.maxXrefChainDepth || !visited.insert(*current).second) {
      return Unexpected(AiImportError{depth >= limits_.maxXrefChainDepth
                                          ? AiImportErrorCode::LimitExceeded
                                          : AiImportErrorCode::MalformedPdf,
                                      "Invalid or cyclic PDF xref chain", *current});
    }
    ++depth;
    std::size_t peekPos = *current;
    std::optional<std::size_t> prevOffset;
    std::optional<std::size_t> hybridXrefStm;
    std::unordered_set<std::uint32_t> classicFree;
    if (IsKeywordToken(ReadNextPdfToken(bytes_, &peekPos, limits_), "xref")) {
      if (auto ok = parseClassicXref(*current, &prevOffset, &hybridXrefStm, &classicFree); !ok) {
        return ok;
      }
      if (hybridXrefStm.has_value() && visited.insert(*hybridXrefStm).second) {
        std::optional<std::size_t> ignoredPrev;
        if (auto ok = parseXrefStream(*hybridXrefStm, &ignoredPrev, &classicFree); !ok) {
          return ok;
        }
      }
    } else if (auto ok = parseXrefStream(*current, &prevOffset, nullptr); !ok) {
      return ok;
    }
    current = prevOffset;
  }
  return {};
}

Expected<std::size_t, AiImportError> ResolveStreamLength(const PdfDocument& doc,
                                                         const PdfDict& dict, std::uint32_t objNum,
                                                         std::size_t availableBytes,
                                                         std::size_t pos) {
  const PdfValue* lengthVal = dict.find("Length");
  std::int64_t streamLength = -1;
  if (lengthVal != nullptr && lengthVal->asInt()) {
    streamLength = *lengthVal->asInt();
  } else if (lengthVal != nullptr && lengthVal->asRef() != nullptr &&
             lengthVal->asRef()->objNum != objNum) {
    auto resolvedLen = doc.resolve(*lengthVal);
    streamLength = (resolvedLen && resolvedLen->asInt()) ? *resolvedLen->asInt() : -1;
  }
  if (streamLength < 0 || static_cast<std::uint64_t>(streamLength) > availableBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid or out-of-bounds stream /Length", pos});
  }
  if (static_cast<std::size_t>(streamLength) > doc.limits().maxStreamCompressedBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Stream exceeds compressed size limit", pos});
  }
  return static_cast<std::size_t>(streamLength);
}

Expected<void, AiImportError> PdfDocument::parseObjectStreamPayload(std::size_t* pos,
                                                                    std::uint32_t objNum,
                                                                    PdfObject* object) const {
  const PdfDict* dict = object->value.asDict();
  bool eolOk = false;
  AdvancePastStreamEol(bytes_, pos, &eolOk);
  if (dict == nullptr || !eolOk) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Malformed PDF stream header", *pos});
  }
  auto streamLength = ResolveStreamLength(*this, *dict, objNum, bytes_.size() - *pos, *pos);
  if (!streamLength) {
    return Unexpected(streamLength.error());
  }
  std::size_t afterStream = *pos + *streamLength;
  if (!IsKeywordToken(ReadNextPdfToken(bytes_, &afterStream, limits_), "endstream")) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Missing 'endstream' keyword", afterStream});
  }
  object->stream = PdfStream{.dict = *dict, .dataOffset = *pos, .dataLength = *streamLength};
  return {};
}

Expected<std::uint32_t, AiImportError> ReadIndirectObjectHeader(std::span<const uint8_t> bytes,
                                                                std::size_t* pos,
                                                                std::uint32_t expectedObjNum,
                                                                std::size_t offset,
                                                                const AiImportLimits& limits) {
  auto numTok = ReadNextPdfToken(bytes, pos, limits);
  auto genTok = ReadNextPdfToken(bytes, pos, limits);
  auto objTok = ReadNextPdfToken(bytes, pos, limits);
  std::uint32_t objNum = 0u;
  std::uint16_t gen = 0u;
  if (!IsNonNegativeIntToken(numTok) ||
      !TryNarrowUint32(static_cast<std::uint64_t>(numTok->intVal), &objNum) ||
      !IsNonNegativeIntToken(genTok) || !TryNarrowUint16(genTok->intVal, &gen) ||
      !IsKeywordToken(objTok, "obj") || (expectedObjNum != 0u && objNum != expectedObjNum)) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Malformed indirect object header", offset});
  }
  return objNum;
}

Expected<const PdfObject*, AiImportError> PdfDocument::parseIndirectObjectAt(
    std::size_t offset, std::uint32_t expectedObjNum) const {
  if (offset >= bytes_.size()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Object offset out of range", offset});
  }
  std::size_t pos = offset;
  auto objNum = ReadIndirectObjectHeader(bytes_, &pos, expectedObjNum, offset, limits_);
  if (!objNum) {
    return Unexpected(objNum.error());
  }
  auto loadGuard = EnterActiveObjectLoad(&activeObjectLoads_, &objectLoadDepth_, *objNum,
                                         limits_.maxIndirectRefDepth, offset);
  if (!loadGuard) {
    return Unexpected(loadGuard.error());
  }
  auto value = ParsePdfValueAt(bytes_, &pos, limits_);
  if (!value) {
    return Unexpected(value.error());
  }
  PdfObject object{.value = std::move(*value)};
  if (IsKeywordToken(ReadNextPdfToken(bytes_, &pos, limits_), "stream")) {
    if (auto ok = parseObjectStreamPayload(&pos, *objNum, &object); !ok) {
      return Unexpected(ok.error());
    }
  }
  if (objectCache_.size() >= limits_.maxObjects) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF object cache exceeds limit", offset});
  }
  auto [it, _] = objectCache_.insert_or_assign(*objNum, std::move(object));
  return &it->second;
}

Expected<std::vector<uint8_t>, AiImportError> PdfDocument::decodeObjStmBytes(
    std::uint32_t objStmNum, std::size_t* countOut, std::size_t* firstOut) const {
  auto it = xref_.find(objStmNum);
  if (it == xref_.end() || it->second.type != XrefEntry::Type::Uncompressed) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Missing object stream referenced by xref", 0u});
  }
  auto stmObj = parseIndirectObjectAt(static_cast<std::size_t>(it->second.field1), objStmNum);
  if (!stmObj || !(*stmObj)->stream.has_value()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Failed to parse PDF object stream", 0u});
  }
  if (!ValidateObjectStreamBounds((*stmObj)->stream->dict, limits_, loadedObjStreamObjects_,
                                  countOut, firstOut)) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Invalid or oversized PDF object stream header", 0u});
  }
  auto decoded = decodeStream(*(*stmObj)->stream);
  if (!decoded || *firstOut > decoded->size()) {
    return Unexpected(decoded ? AiImportError{AiImportErrorCode::MalformedPdf,
                                              "Object stream /First exceeds decoded length", 0u}
                              : decoded.error());
  }
  return decoded;
}

Expected<void, AiImportError> PdfDocument::cacheObjStmMembers(
    std::uint32_t objStmNum, std::span<const uint8_t> decoded,
    const std::vector<std::pair<std::uint32_t, std::size_t>>& entries) const {
  for (const auto& [memberObjNum, memberPos] : entries) {
    auto xrefIt = xref_.find(memberObjNum);
    if (xrefIt == xref_.end() || xrefIt->second.type != XrefEntry::Type::Compressed ||
        xrefIt->second.field1 != objStmNum) {
      continue;
    }
    std::size_t pos = memberPos;
    auto val = ParsePdfValueAt(decoded, &pos, limits_);
    if (!val || objectCache_.size() >= limits_.maxObjects) {
      return Unexpected(!val ? val.error()
                             : AiImportError{AiImportErrorCode::LimitExceeded,
                                             "PDF object cache exceeds limit", 0u});
    }
    objectCache_.insert_or_assign(memberObjNum, PdfObject{.value = std::move(*val)});
    ++loadedObjStreamObjects_;
  }
  return {};
}

Expected<void, AiImportError> PdfDocument::loadObjectStream(std::uint32_t objStmNum) const {
  if (objStmNum == 0u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid object stream number 0", 0u});
  }
  if (loadedObjStreams_.count(objStmNum) > 0u) {
    return {};
  }
  if (!activeObjStreams_.insert(objStmNum).second) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Cycle detected while loading PDF object stream", 0u});
  }
  NodeGuard guard{&activeObjStreams_, objStmNum};
  std::size_t count = 0u;
  std::size_t first = 0u;
  auto decoded = decodeObjStmBytes(objStmNum, &count, &first);
  if (!decoded) {
    return Unexpected(decoded.error());
  }
  auto entries = ParseObjStmIndex(*decoded, count, first, limits_);
  if (!entries) {
    return Unexpected(entries.error());
  }
  if (auto ok = cacheObjStmMembers(objStmNum, *decoded, *entries); !ok) {
    return ok;
  }
  loadedObjStreams_.insert(objStmNum);
  return {};
}

Expected<const PdfObject*, AiImportError> PdfDocument::getObject(std::uint32_t objNum) const {
  if (auto cached = objectCache_.find(objNum); cached != objectCache_.end()) {
    return &cached->second;
  }
  auto it = xref_.find(objNum);
  if (it == xref_.end() || it->second.type == XrefEntry::Type::Free) {
    return nullptr;
  }
  if (it->second.type == XrefEntry::Type::Uncompressed) {
    return parseIndirectObjectAt(static_cast<std::size_t>(it->second.field1), objNum);
  }
  std::uint32_t objStmNum = 0u;
  if (!TryNarrowUint32(it->second.field1, &objStmNum)) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Object stream number overflow", 0u});
  }
  if (auto ok = loadObjectStream(objStmNum); !ok) {
    return Unexpected(ok.error());
  }
  auto cached = objectCache_.find(objNum);
  return cached != objectCache_.end() ? &cached->second : nullptr;
}

Expected<PdfValue, AiImportError> PdfDocument::resolve(const PdfValue& value,
                                                       std::size_t depth) const {
  const PdfRef* ref = value.asRef();
  if (ref == nullptr) {
    return value;
  }
  if (depth >= limits_.maxIndirectRefDepth) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Indirect object reference depth exceeds limit", 0u});
  }
  auto obj = getObject(ref->objNum);
  if (!obj) {
    return Unexpected(obj.error());
  }
  return *obj == nullptr ? PdfValue{.data = PdfNull{}} : resolve((*obj)->value, depth + 1u);
}

Expected<const PdfDict*, AiImportError> PdfDocument::resolveDict(const PdfValue& value) const {
  const PdfValue* cur = &value;
  for (std::size_t depth = 0u; depth <= limits_.maxIndirectRefDepth; ++depth) {
    const PdfRef* ref = cur->asRef();
    if (ref == nullptr) {
      return cur->asDict();
    }
    auto obj = getObject(ref->objNum);
    if (!obj) {
      return Unexpected(obj.error());
    }
    if (*obj == nullptr) {
      return nullptr;
    }
    cur = &(*obj)->value;
  }
  return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                  "Indirect object reference depth exceeds limit", 0u});
}

Expected<const PdfStream*, AiImportError> PdfDocument::resolveStream(const PdfValue& value) const {
  const PdfValue* cur = &value;
  for (std::size_t depth = 0u; depth <= limits_.maxIndirectRefDepth; ++depth) {
    const PdfRef* ref = cur->asRef();
    if (ref == nullptr) {
      return nullptr;
    }
    auto obj = getObject(ref->objNum);
    if (!obj) {
      return Unexpected(obj.error());
    }
    if (*obj == nullptr) {
      return nullptr;
    }
    if ((*obj)->stream.has_value()) {
      return &(*(*obj)->stream);
    }
    cur = &(*obj)->value;
  }
  return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                  "Indirect object reference depth exceeds limit", 0u});
}

Expected<std::vector<uint8_t>, AiImportError> PdfDocument::decodeStream(
    const PdfStream& stream) const {
  std::span<const uint8_t> raw;
  if (stream.useOwnedData) {
    raw = stream.ownedData;
  } else {
    if (stream.dataOffset > bytes_.size() ||
        stream.dataLength > bytes_.size() - stream.dataOffset) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Stream payload out of bounds", 0u});
    }
    raw = bytes_.subspan(stream.dataOffset, stream.dataLength);
  }
  std::vector<StreamFilterSpec> filters;
  if (const PdfValue* filterVal = stream.dict.find("Filter"); filterVal != nullptr) {
    if (auto ok = ParseFilterNameList(*this, *filterVal, &filters); !ok) {
      return Unexpected(ok.error());
    }
  }
  if (const PdfValue* parmsVal = stream.dict.find("DecodeParms");
      parmsVal != nullptr && !filters.empty()) {
    if (auto ok = ParseDecodeParms(*this, *parmsVal, &filters); !ok) {
      return Unexpected(ok.error());
    }
  }
  return DecodeStreamFilterChain(raw, filters, limits_, &totalDecodedBytes_);
}

Expected<std::optional<PdfPageInfo>, AiImportError> PdfDocument::findPageInKids(
    const PdfDict& dict, const PdfDict& resources, const std::optional<PdfRect>& mediaBox,
    const std::optional<PdfRect>& cropBox, int rotate, std::size_t targetIndex,
    std::size_t* seenCount, std::size_t* visitedNodes,
    std::unordered_set<std::uint32_t>* activeNodes, std::size_t depth) const {
  const PdfValue* kidsVal = dict.find("Kids");
  if (kidsVal == nullptr) {
    return std::optional<PdfPageInfo>{std::nullopt};
  }
  auto resolvedKids = resolve(*kidsVal);
  if (!resolvedKids || resolvedKids->asArray() == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid /Kids array in /Pages", 0u});
  }
  for (const PdfValue& kid : resolvedKids->asArray()->items) {
    auto found = findPageRecursive(kid, resources, mediaBox, cropBox, rotate, targetIndex,
                                   seenCount, visitedNodes, activeNodes, depth + 1u);
    if (!found.has_value() || found->has_value()) {
      return found;
    }
  }
  return std::optional<PdfPageInfo>{std::nullopt};
}

bool IsPagesNode(const PdfDict& dict) {
  const PdfValue* typeVal = dict.find("Type");
  if (typeVal != nullptr && typeVal->asName() != nullptr) {
    return *typeVal->asName() == "Pages";
  }
  return dict.find("Kids") != nullptr;
}

PdfPageInfo BuildPageInfo(const PdfDict& dict, PdfDict resources,
                          const std::optional<PdfRect>& mediaBox,
                          const std::optional<PdfRect>& cropBox, int rotate) {
  PdfPageInfo info;
  info.pageDict = dict;
  info.resources = std::move(resources);
  info.usedDefaultBox = !mediaBox.has_value();
  info.mediaBox = mediaBox.value_or(PdfRect{.llx = 0.0, .lly = 0.0, .urx = 612.0, .ury = 792.0});
  info.cropBox = cropBox.has_value() ? IntersectRects(info.mediaBox, *cropBox) : info.mediaBox;
  info.rotateDegrees = rotate;
  return info;
}

void InheritPageResourcesAndRotate(const PdfDocument& doc, const PdfDict& dict, PdfDict* resources,
                                   int* rotate) {
  if (const PdfValue* resVal = dict.find("Resources"); resVal != nullptr) {
    if (auto resDict = doc.resolveDict(*resVal); resDict && *resDict != nullptr) {
      MergeResources(doc, resources, **resDict);
    }
  }
  if (const PdfValue* rotVal = dict.find("Rotate"); rotVal != nullptr) {
    if (auto r = doc.resolve(*rotVal); r && r->asInt()) {
      *rotate = NormalizeRotate(*r->asInt());
    }
  }
}

std::optional<PdfRect> ResolveBoxOrFallback(const PdfDocument& doc, const PdfDict& dict,
                                            std::string_view key,
                                            const std::optional<PdfRect>& fallback) {
  const auto local = ParseRectValue(doc, dict.find(key));
  return local.has_value() ? local : fallback;
}

Expected<std::uint32_t, AiImportError> PdfDocument::checkPageRecursion(
    const PdfValue& nodeRef, std::size_t* visitedNodes,
    std::unordered_set<std::uint32_t>* activeNodes, std::size_t depth) const {
  if (depth > limits_.maxNestingDepth || ++(*visitedNodes) > limits_.maxPagesVisited) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF /Pages tree exceeds limit", 0u});
  }
  const std::uint32_t refId = nodeRef.asRef() != nullptr ? nodeRef.asRef()->objNum : 0u;
  if (refId != 0u && !activeNodes->insert(refId).second) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Cycle detected in /Pages tree", 0u});
  }
  return refId;
}

Expected<std::optional<PdfPageInfo>, AiImportError> PdfDocument::findPageRecursive(
    const PdfValue& nodeRef, const PdfDict& inheritedResources,
    const std::optional<PdfRect>& inheritedMediaBox, const std::optional<PdfRect>& inheritedCropBox,
    int inheritedRotate, std::size_t targetIndex, std::size_t* seenCount, std::size_t* visitedNodes,
    std::unordered_set<std::uint32_t>* activeNodes, std::size_t depth) const {
  auto refId = checkPageRecursion(nodeRef, visitedNodes, activeNodes, depth);
  if (!refId) {
    return Unexpected(refId.error());
  }
  NodeGuard guard{activeNodes, *refId};
  auto dictRes = resolveDict(nodeRef);
  if (!dictRes) {
    return Unexpected(dictRes.error());
  }
  if (*dictRes == nullptr) {
    return std::optional<PdfPageInfo>{std::nullopt};
  }
  PdfDict resources = inheritedResources;
  int rotate = inheritedRotate;
  InheritPageResourcesAndRotate(*this, **dictRes, &resources, &rotate);
  const auto mediaBox = ResolveBoxOrFallback(*this, **dictRes, "MediaBox", inheritedMediaBox);
  const auto cropBox = ResolveBoxOrFallback(*this, **dictRes, "CropBox", inheritedCropBox);
  if (IsPagesNode(**dictRes)) {
    return findPageInKids(**dictRes, resources, mediaBox, cropBox, rotate, targetIndex, seenCount,
                          visitedNodes, activeNodes, depth);
  }
  if (*seenCount == targetIndex) {
    return std::optional<PdfPageInfo>{
        BuildPageInfo(**dictRes, std::move(resources), mediaBox, cropBox, rotate)};
  }
  ++(*seenCount);
  return std::optional<PdfPageInfo>{std::nullopt};
}

Expected<PdfPageInfo, AiImportError> PdfDocument::getPage(std::size_t pageIndex) const {
  auto catalogRes = resolveDict(rootValue_);
  if (!catalogRes || *catalogRes == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid PDF /Root catalog", 0u});
  }
  const PdfValue* pagesRef = (*catalogRes)->find("Pages");
  if (pagesRef == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MissingPage, "PDF catalog missing /Pages tree", 0u});
  }
  std::size_t seen = 0u;
  std::size_t visited = 0u;
  std::unordered_set<std::uint32_t> active;
  auto found = findPageRecursive(*pagesRef, PdfDict{}, std::nullopt, std::nullopt, 0, pageIndex,
                                 &seen, &visited, &active, 0u);
  if (!found.has_value()) {
    return Unexpected(found.error());
  }
  if (!found->has_value()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MissingPage, "Requested page index does not exist", 0u});
  }
  return std::move(**found);
}

}  // namespace donner::editor::ai_import
