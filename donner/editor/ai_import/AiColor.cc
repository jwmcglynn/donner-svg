#include "donner/editor/ai_import/AiColor.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <utility>

namespace donner::editor::ai_import {
namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

bool IsOneOf(std::string_view value, std::initializer_list<std::string_view> candidates) {
  for (std::string_view item : candidates) {
    if (value == item) {
      return true;
    }
  }
  return false;
}

double Clamp01(double v) {
  return std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0;
}

bool TryDoubleToInt64(double v, std::int64_t* out) {
  // SPEC: 2^63 is exact in IEEE-754 double, whereas INT64_MAX rounds up to 2^63.
  constexpr double kMinInt64 = -9223372036854775808.0;
  constexpr double kExclusiveMaxInt64 = 9223372036854775808.0;
  if (!std::isfinite(v) || v < kMinInt64 || v >= kExclusiveMaxInt64) {
    return false;
  }
  *out = static_cast<std::int64_t>(v);
  return true;
}

bool TryDoubleToInt32(double v, std::int32_t* out) {
  if (!std::isfinite(v) || std::floor(v) != v ||
      v < static_cast<double>(std::numeric_limits<std::int32_t>::min()) ||
      v > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
    return false;
  }
  *out = static_cast<std::int32_t>(v);
  return true;
}

bool TryDoubleToSize(double v, std::size_t maxAllowed, std::size_t* out) {
  if (!std::isfinite(v) || v < 0.0 || v > static_cast<double>(maxAllowed)) {
    return false;
  }
  *out = static_cast<std::size_t>(v);
  return true;
}

std::string FormatExactDouble(double value) {
  std::array<char, 64> buf{};
  const auto [ptr, ec] =
      std::to_chars(buf.data(), buf.data() + buf.size(), value, std::chars_format::general, 15);
  return ec == std::errc{} ? std::string(buf.data(), static_cast<std::size_t>(ptr - buf.data()))
                           : std::string("0");
}

Expected<void, AiImportError> ChargeFunctionValues(std::size_t* remainingValues,
                                                   std::size_t count) {
  if (remainingValues != nullptr) {
    if (count > *remainingValues) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "PDF function value budget exceeded", 0u});
    }
    *remainingValues -= count;
  }
  return {};
}

std::vector<double> ReadNumberArray(const PdfDocument& doc, const PdfValue* value, bool* validOut,
                                    std::size_t* remainingValues = nullptr,
                                    bool* limitExceededOut = nullptr) {
  std::vector<double> out;
  if (value == nullptr) {
    return out;
  }
  auto resolved = doc.resolve(*value);
  if (!resolved || resolved->asArray() == nullptr) {
    *validOut = false;
    return out;
  }
  if (!ChargeFunctionValues(remainingValues, resolved->asArray()->items.size())) {
    *validOut = false;
    if (limitExceededOut != nullptr) {
      *limitExceededOut = true;
    }
    return {};
  }
  out.reserve(resolved->asArray()->items.size());
  for (const PdfValue& item : resolved->asArray()->items) {
    auto r = doc.resolve(item);
    if (!r || !r->asDouble() || !std::isfinite(*r->asDouble())) {
      *validOut = false;
      return {};
    }
    out.push_back(*r->asDouble());
  }
  return out;
}

std::vector<int> ReadPositiveIntArray(const PdfDocument& doc, const PdfValue* value,
                                      std::size_t* remainingValues = nullptr,
                                      bool* limitExceededOut = nullptr) {
  std::vector<int> out;
  if (value == nullptr) {
    return out;
  }
  auto resolved = doc.resolve(*value);
  if (!resolved || resolved->asArray() == nullptr) {
    return out;
  }
  if (!ChargeFunctionValues(remainingValues, resolved->asArray()->items.size())) {
    if (limitExceededOut != nullptr) {
      *limitExceededOut = true;
    }
    return {};
  }
  out.reserve(resolved->asArray()->items.size());
  for (const PdfValue& item : resolved->asArray()->items) {
    auto r = doc.resolve(item);
    if (!r || !r->asInt() || *r->asInt() <= 0 || *r->asInt() > std::numeric_limits<int>::max()) {
      return {};
    }
    out.push_back(static_cast<int>(*r->asInt()));
  }
  return out;
}

std::vector<double> ClampToPairs(std::vector<double> vals, const std::vector<double>& bounds) {
  for (std::size_t i = 0u; i < vals.size() && (2u * i + 1u) < bounds.size(); ++i) {
    const double lo = bounds[2u * i];
    const double hi = bounds[2u * i + 1u];
    vals[i] = std::clamp(vals[i], std::min(lo, hi), std::max(lo, hi));
  }
  return vals;
}

bool HandlePsBrace(std::string_view text, int* braceDepth, bool* sawOpen, bool* sawClose,
                   std::vector<std::string>* out) {
  if (text == "{") {
    if (*sawOpen || *sawClose) {
      return false;
    }
    *sawOpen = true;
    *braceDepth = 1;
    out->push_back("{");
    return true;
  }
  if (*braceDepth != 1) {
    return false;
  }
  *braceDepth = 0;
  *sawClose = true;
  out->push_back("}");
  return true;
}

bool IsSupportedPsKeyword(std::string_view tok) {
  return IsOneOf(tok,
                 {"true",    "false", "dup",   "pop",      "exch", "copy", "index", "roll", "add",
                  "sub",     "mul",   "div",   "idiv",     "mod",  "min",  "max",   "neg",  "abs",
                  "ceiling", "floor", "round", "truncate", "sqrt", "cvr",  "cvi",   "eq",   "ne",
                  "gt",      "ge",    "lt",    "le",       "and",  "or",   "xor",   "not"});
}

bool TryParsePsNumber(std::string_view token, double* out);

bool AppendPsToken(PdfToken* tok, int* braceDepth, bool* sawOpen, bool* sawClose,
                   std::vector<std::string>* out) {
  if (tok->kind == PdfToken::Kind::Keyword && (tok->text == "{" || tok->text == "}")) {
    return HandlePsBrace(tok->text, braceDepth, sawOpen, sawClose, out);
  }
  if (tok->kind == PdfToken::Kind::NumberInt) {
    out->push_back(std::to_string(tok->intVal));
    return true;
  }
  if (tok->kind == PdfToken::Kind::NumberReal) {
    out->push_back(FormatExactDouble(tok->realVal));
    return true;
  }
  if (tok->kind == PdfToken::Kind::Keyword && *braceDepth == 1) {
    double numVal = 0.0;
    if (TryParsePsNumber(tok->text, &numVal)) {
      out->push_back(FormatExactDouble(numVal));
      return true;
    }
    if (!IsSupportedPsKeyword(tok->text)) {
      return false;
    }
    out->push_back(std::move(tok->text));
    return true;
  }
  return false;
}

bool ParsePsTokens(std::span<const uint8_t> data, std::vector<std::string>* out,
                   const AiImportLimits& limits) {
  std::size_t pos = 0u;
  int braceDepth = 0;
  bool sawOpen = false;
  bool sawClose = false;
  while (pos < data.size()) {
    auto tok = ReadNextPdfToken(data, &pos, limits);
    if (!tok) {
      return false;
    }
    if (tok->kind == PdfToken::Kind::Eof) {
      break;
    }
    if (out->size() >= limits.maxFunctionOps ||
        !AppendPsToken(&*tok, &braceDepth, &sawOpen, &sawClose, out)) {
      return false;
    }
  }
  return sawOpen && sawClose && braceDepth == 0;
}

struct PsValue {
  bool isBool = false;
  double num = 0.0;
  bool flag = false;
};

struct PsMachine {
  std::vector<PsValue> stack;
  std::size_t maxDepth = 64u;

  bool popNum(double* out) {
    if (stack.empty() || stack.back().isBool) {
      return false;
    }
    *out = stack.back().num;
    stack.pop_back();
    return true;
  }

  bool pushNum(double v) {
    if (!std::isfinite(v) || stack.size() >= maxDepth) {
      return false;
    }
    stack.push_back(PsValue{.num = v});
    return true;
  }

  bool pushBool(bool b) {
    if (stack.size() >= maxDepth) {
      return false;
    }
    stack.push_back(PsValue{.isBool = true, .flag = b});
    return true;
  }
};

struct DecimalAccum {
  bool sawDigit = false;
  bool sawDot = false;
  double intPart = 0.0;
  double fracInt = 0.0;
  int fracDigits = 0;
};

bool AccumulateDecimalChar(char ch, DecimalAccum* acc) {
  if (ch >= '0' && ch <= '9') {
    acc->sawDigit = true;
    const double digit = static_cast<double>(ch - '0');
    if (!acc->sawDot) {
      acc->intPart = acc->intPart * 10.0 + digit;
    } else if (acc->fracDigits < 15) {
      acc->fracInt = acc->fracInt * 10.0 + digit;
      ++acc->fracDigits;
    }
    return true;
  }
  if (ch == '.' && !acc->sawDot) {
    acc->sawDot = true;
    return true;
  }
  return false;
}

bool ParsePsExponent(std::string_view token, std::size_t idx, int* expOut) {
  if (idx >= token.size()) {
    return false;
  }
  const bool neg = token[idx] == '-';
  if (token[idx] == '+' || token[idx] == '-') {
    ++idx;
  }
  if (idx >= token.size()) {
    return false;
  }
  int exp = 0;
  for (; idx < token.size(); ++idx) {
    if (token[idx] < '0' || token[idx] > '9') {
      return false;
    }
    exp = std::min(exp * 10 + (token[idx] - '0'), 10000);
  }
  *expOut = neg ? -exp : exp;
  return true;
}

bool ParsePsMantissa(std::string_view mantissa, double* out) {
  if (mantissa.empty()) {
    return false;
  }
  const bool neg = mantissa[0] == '-';
  const std::size_t start = IsOneOf(mantissa.substr(0u, 1u), {"+", "-"}) ? 1u : 0u;
  DecimalAccum acc;
  for (std::size_t i = start; i < mantissa.size(); ++i) {
    if (!AccumulateDecimalChar(mantissa[i], &acc)) {
      return false;
    }
  }
  const double frac = acc.fracDigits > 0 ? acc.fracInt / std::pow(10.0, acc.fracDigits) : 0.0;
  *out = neg ? -(acc.intPart + frac) : (acc.intPart + frac);
  return acc.sawDigit;
}

bool TryParsePsNumber(std::string_view token, double* out) {
  const std::size_t expPos = token.find_first_of("eE");
  double mag = 0.0;
  if (!ParsePsMantissa(token.substr(0u, expPos), &mag)) {
    return false;
  }
  if (expPos != std::string_view::npos) {
    int exp = 0;
    if (!ParsePsExponent(token, expPos + 1u, &exp)) {
      return false;
    }
    mag = (mag == 0.0) ? 0.0 : mag * std::pow(10.0, exp);
  }
  *out = mag;
  return std::isfinite(*out);
}

bool ExecPsCopy(PsMachine* m) {
  double nVal = 0.0;
  std::size_t n = 0u;
  if (!m->popNum(&nVal) || !TryDoubleToSize(nVal, m->stack.size(), &n) ||
      n > m->maxDepth - m->stack.size()) {
    return false;
  }
  const std::size_t base = m->stack.size() - n;
  for (std::size_t i = 0u; i < n; ++i) {
    m->stack.push_back(m->stack[base + i]);
  }
  return true;
}

bool ExecPsIndex(PsMachine* m) {
  double nVal = 0.0;
  std::size_t n = 0u;
  if (!m->popNum(&nVal) || !TryDoubleToSize(nVal, m->stack.size(), &n) || n >= m->stack.size() ||
      m->stack.size() >= m->maxDepth) {
    return false;
  }
  m->stack.push_back(m->stack[m->stack.size() - 1u - n]);
  return true;
}

bool ExecPsRoll(PsMachine* m) {
  double jVal = 0.0;
  double nVal = 0.0;
  std::size_t n = 0u;
  std::int64_t j = 0;
  if (!m->popNum(&jVal) || !m->popNum(&nVal) || !TryDoubleToSize(nVal, m->stack.size(), &n) ||
      !TryDoubleToInt64(jVal, &j)) {
    return false;
  }
  if (n > 1u) {
    std::int64_t shift = j % static_cast<std::int64_t>(n);
    if (shift < 0) {
      shift += static_cast<std::int64_t>(n);
    }
    auto beginIt = m->stack.end() - static_cast<std::ptrdiff_t>(n);
    std::rotate(beginIt, m->stack.end() - static_cast<std::ptrdiff_t>(shift), m->stack.end());
  }
  return true;
}

bool ExecPsStackOp(std::string_view tok, PsMachine* m) {
  if (tok == "dup") {
    if (m->stack.empty() || m->stack.size() >= m->maxDepth) {
      return false;
    }
    m->stack.push_back(m->stack.back());
    return true;
  }
  if (tok == "pop") {
    if (m->stack.empty()) {
      return false;
    }
    m->stack.pop_back();
    return true;
  }
  if (tok == "exch") {
    if (m->stack.size() < 2u) {
      return false;
    }
    std::swap(m->stack[m->stack.size() - 1u], m->stack[m->stack.size() - 2u]);
    return true;
  }
  if (tok == "copy") {
    return ExecPsCopy(m);
  }
  return tok == "index" ? ExecPsIndex(m) : ExecPsRoll(m);
}

bool ExecPsIntDivMod(std::string_view tok, double a, double b, PsMachine* m) {
  std::int64_t ai = 0;
  std::int64_t bi = 0;
  if (!TryDoubleToInt64(a, &ai) || !TryDoubleToInt64(b, &bi) || bi == 0 ||
      (ai == std::numeric_limits<std::int64_t>::min() && bi == -1)) {
    return false;
  }
  return m->pushNum(static_cast<double>(tok == "idiv" ? (ai / bi) : (ai % bi)));
}

bool ExecPsBinaryMath(std::string_view tok, PsMachine* m) {
  double b = 0.0;
  double a = 0.0;
  if (!m->popNum(&b) || !m->popNum(&a)) {
    return false;
  }
  if (tok == "add") {
    return m->pushNum(a + b);
  }
  if (tok == "sub") {
    return m->pushNum(a - b);
  }
  if (tok == "mul") {
    return m->pushNum(a * b);
  }
  if (tok == "div") {
    return b != 0.0 && m->pushNum(a / b);
  }
  if (tok == "min" || tok == "max") {
    return m->pushNum(tok == "min" ? std::min(a, b) : std::max(a, b));
  }
  return ExecPsIntDivMod(tok, a, b, m);
}

double PostScriptRound(double a) {
  const double floored = std::floor(a);
  return (a - floored) >= 0.5 ? (floored + 1.0) : floored;
}

bool ExecPsUnaryMath(std::string_view tok, PsMachine* m) {
  double a = 0.0;
  if (!m->popNum(&a)) {
    return false;
  }
  if (tok == "neg") {
    return m->pushNum(-a);
  }
  if (tok == "abs") {
    return m->pushNum(std::abs(a));
  }
  if (tok == "ceiling") {
    return m->pushNum(std::ceil(a));
  }
  if (tok == "floor") {
    return m->pushNum(std::floor(a));
  }
  if (tok == "round") {
    // SPEC: PostScript `round` breaks half-integer ties toward positive infinity.
    return m->pushNum(PostScriptRound(a));
  }
  if (tok == "sqrt") {
    return a >= 0.0 && m->pushNum(std::sqrt(a));
  }
  return m->pushNum(tok == "cvr" ? a : std::trunc(a));
}

bool ExecPsCompare(std::string_view tok, PsMachine* m) {
  double b = 0.0;
  double a = 0.0;
  if (!m->popNum(&b) || !m->popNum(&a)) {
    return false;
  }
  if (tok == "eq") {
    return m->pushBool(a == b);
  }
  if (tok == "ne") {
    return m->pushBool(a != b);
  }
  if (tok == "gt") {
    return m->pushBool(a > b);
  }
  if (tok == "ge") {
    return m->pushBool(a >= b);
  }
  return m->pushBool(tok == "lt" ? (a < b) : (a <= b));
}

bool ExecPsNot(PsMachine* m) {
  if (m->stack.empty()) {
    return false;
  }
  const PsValue a = m->stack.back();
  m->stack.pop_back();
  if (a.isBool) {
    return m->pushBool(!a.flag);
  }
  std::int32_t ai = 0;
  if (!TryDoubleToInt32(a.num, &ai)) {
    return false;
  }
  return m->pushNum(
      static_cast<double>(static_cast<std::int32_t>(~static_cast<std::uint32_t>(ai))));
}

bool ExecPsBinaryBitwise(std::string_view tok, const PsValue& a, const PsValue& b, PsMachine* m) {
  std::int32_t ai = 0;
  std::int32_t bi = 0;
  if (!TryDoubleToInt32(a.num, &ai) || !TryDoubleToInt32(b.num, &bi)) {
    return false;
  }
  const std::uint32_t au = static_cast<std::uint32_t>(ai);
  const std::uint32_t bu = static_cast<std::uint32_t>(bi);
  const std::uint32_t r = tok == "and" ? (au & bu) : (tok == "or" ? (au | bu) : (au ^ bu));
  return m->pushNum(static_cast<double>(static_cast<std::int32_t>(r)));
}

bool ExecPsBitwiseOrLogic(std::string_view tok, PsMachine* m) {
  if (tok == "not") {
    return ExecPsNot(m);
  }
  if (m->stack.size() < 2u ||
      m->stack[m->stack.size() - 1u].isBool != m->stack[m->stack.size() - 2u].isBool) {
    return false;
  }
  const PsValue b = m->stack.back();
  m->stack.pop_back();
  const PsValue a = m->stack.back();
  m->stack.pop_back();
  if (a.isBool) {
    return m->pushBool(tok == "and" ? (a.flag && b.flag)
                                    : (tok == "or" ? (a.flag || b.flag) : (a.flag != b.flag)));
  }
  return ExecPsBinaryBitwise(tok, a, b, m);
}

bool ExecPsKeyword(std::string_view tok, PsMachine* m) {
  if (IsOneOf(tok, {"true", "false"})) {
    return m->pushBool(tok == "true");
  }
  if (IsOneOf(tok, {"dup", "pop", "exch", "copy", "index", "roll"})) {
    return ExecPsStackOp(tok, m);
  }
  if (IsOneOf(tok, {"add", "sub", "mul", "div", "idiv", "mod", "min", "max"})) {
    return ExecPsBinaryMath(tok, m);
  }
  if (IsOneOf(tok, {"neg", "abs", "ceiling", "floor", "round", "truncate", "sqrt", "cvr", "cvi"})) {
    return ExecPsUnaryMath(tok, m);
  }
  if (IsOneOf(tok, {"eq", "ne", "gt", "ge", "lt", "le"})) {
    return ExecPsCompare(tok, m);
  }
  return IsOneOf(tok, {"and", "or", "xor", "not"}) && ExecPsBitwiseOrLogic(tok, m);
}

bool RunPsTokens(const std::vector<std::string>& tokens, const AiImportLimits& limits,
                 PsMachine* machine) {
  std::size_t ops = 0u;
  for (std::size_t ip = 1u; ip + 1u < tokens.size(); ++ip) {
    if (++ops > limits.maxFunctionOps) {
      return false;
    }
    double literal = 0.0;
    const bool ok = TryParsePsNumber(tokens[ip], &literal) ? machine->pushNum(literal)
                                                           : ExecPsKeyword(tokens[ip], machine);
    if (!ok) {
      return false;
    }
  }
  return true;
}

std::vector<double> EvalPostScriptCalculator(const std::vector<std::string>& tokens,
                                             std::span<const double> inputs,
                                             const AiImportLimits& limits) {
  PsMachine machine{.maxDepth = limits.maxFunctionStackDepth};
  for (double v : inputs) {
    if (!machine.pushNum(v)) {
      return {};
    }
  }
  if (tokens.size() < 2u || tokens.front() != "{" || tokens.back() != "}" ||
      !RunPsTokens(tokens, limits, &machine)) {
    return {};
  }
  std::vector<double> out;
  out.reserve(machine.stack.size());
  for (const PsValue& val : machine.stack) {
    if (val.isBool) {
      return {};
    }
    out.push_back(val.num);
  }
  return out;
}

std::size_t ReadSampleBits(std::span<const uint8_t> data, std::size_t sampleIndex, int bits) {
  if (bits <= 0 ||
      sampleIndex > std::numeric_limits<std::uint64_t>::max() / static_cast<std::uint64_t>(bits)) {
    return 0u;
  }
  const std::uint64_t bitOffset =
      static_cast<std::uint64_t>(sampleIndex) * static_cast<std::uint64_t>(bits);
  std::uint64_t value = 0u;
  for (int i = 0; i < bits; ++i) {
    const std::uint64_t pos = bitOffset + static_cast<std::uint64_t>(i);
    const std::size_t bytePos = static_cast<std::size_t>(pos / 8u);
    if (bytePos >= data.size()) {
      return 0u;
    }
    value = (value << 1u) | ((data[bytePos] >> (7 - static_cast<int>(pos % 8u))) & 1u);
  }
  return static_cast<std::size_t>(value);
}

bool ValidSampleBitsPerSample(int bps) {
  return bps == 1 || bps == 2 || bps == 4 || bps == 8 || bps == 12 || bps == 16 || bps == 24 ||
         bps == 32;
}

Expected<std::int64_t, AiImportError> ResolveRequiredInt(const PdfDocument& doc,
                                                         const PdfDict& dict, std::string_view key,
                                                         const char* errorMsg) {
  const PdfValue* val = dict.find(key);
  if (val == nullptr) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf, errorMsg, 0u});
  }
  auto r = doc.resolve(*val);
  if (!r || !r->asInt()) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf, errorMsg, 0u});
  }
  return *r->asInt();
}

Expected<double, AiImportError> ResolveRequiredFiniteDouble(const PdfDocument& doc,
                                                            const PdfDict& dict,
                                                            std::string_view key,
                                                            const char* errorMsg) {
  const PdfValue* val = dict.find(key);
  if (val == nullptr) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf, errorMsg, 0u});
  }
  auto r = doc.resolve(*val);
  if (!r || !r->asDouble() || !std::isfinite(*r->asDouble())) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf, errorMsg, 0u});
  }
  return *r->asDouble();
}

Expected<void, AiImportError> ReadOptionalBitsPerSample(const PdfDocument& doc, const PdfDict& dict,
                                                        int* bitsPerSample) {
  if (dict.find("BitsPerSample") == nullptr) {
    return {};
  }
  auto bps = ResolveRequiredInt(doc, dict, "BitsPerSample", "Invalid Type 0 /BitsPerSample");
  if (!bps || *bps < 1 || *bps > 32) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid Type 0 /BitsPerSample", 0u});
  }
  *bitsPerSample = static_cast<int>(*bps);
  return {};
}

Expected<void, AiImportError> ReadType0EncodeDecode(const PdfDocument& doc, const PdfDict& dict,
                                                    std::vector<double>* encode,
                                                    std::vector<double>* decode,
                                                    std::size_t* remainingValues) {
  bool ok = true;
  bool limitExceeded = false;
  *encode = ReadNumberArray(doc, dict.find("Encode"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (ok) {
    *decode = ReadNumberArray(doc, dict.find("Decode"), &ok, remainingValues, &limitExceeded);
  }
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (!ok) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid Type 0 /Encode or /Decode", 0u});
  }
  return {};
}

Expected<void, AiImportError> ParseType0Fields(const PdfDocument& doc, const PdfValue& spec,
                                               const PdfDict& dict, std::vector<int>* sizes,
                                               int* bitsPerSample, std::vector<double>* encode,
                                               std::vector<double>* decode,
                                               std::vector<uint8_t>* samples,
                                               std::size_t inputCount, std::size_t outputCount,
                                               std::size_t* remainingValues) {
  auto streamRes = doc.resolveStream(spec);
  if (!streamRes || *streamRes == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Type 0 function missing stream", 0u});
  }
  bool limitExceeded = false;
  *sizes = ReadPositiveIntArray(doc, dict.find("Size"), remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (auto ok = ReadOptionalBitsPerSample(doc, dict, bitsPerSample); !ok) {
    return ok;
  }
  if (sizes->size() != inputCount || inputCount > 8u || outputCount == 0u ||
      !ValidSampleBitsPerSample(*bitsPerSample)) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid Type 0 function parameters", 0u});
  }
  if (auto ok = ReadType0EncodeDecode(doc, dict, encode, decode, remainingValues); !ok) {
    return ok;
  }
  auto decoded = doc.decodeStream(**streamRes);
  if (!decoded) {
    return Unexpected(decoded.error());
  }
  *samples = std::move(*decoded);
  return {};
}

Expected<void, AiImportError> ParseType2Fields(const PdfDocument& doc, const PdfDict& dict,
                                               std::size_t inputCount, std::vector<double>* c0,
                                               std::vector<double>* c1, double* exponent,
                                               std::size_t* outputCount,
                                               std::size_t* remainingValues) {
  if (inputCount != 1u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Type 2 function requires 1D /Domain", 0u});
  }
  bool ok = true;
  bool limitExceeded = false;
  *c0 = ReadNumberArray(doc, dict.find("C0"), &ok, remainingValues, &limitExceeded);
  *c1 = ReadNumberArray(doc, dict.find("C1"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (!ok) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid Type 2 /C0 or /C1", 0u});
  }
  if (c0->empty()) {
    *c0 = {0.0};
  }
  if (c1->empty()) {
    *c1 = {1.0};
  }
  auto nVal = ResolveRequiredFiniteDouble(doc, dict, "N", "Type 2 function missing valid /N");
  if (!nVal || c0->size() != c1->size()) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid Type 2 function /N, /C0, or /C1", 0u});
  }
  *exponent = *nVal;
  *outputCount = *outputCount == 0u ? c0->size() : *outputCount;
  return {};
}

bool AreBoundsMonotonic(const std::vector<double>& bounds) {
  for (std::size_t i = 1u; i < bounds.size(); ++i) {
    if (bounds[i] < bounds[i - 1u]) {
      return false;
    }
  }
  return true;
}

Expected<void, AiImportError> ParseType3SubFunctions(const PdfDocument& doc, const PdfArray& arr,
                                                     std::vector<PdfFunction>* subFunctions,
                                                     std::size_t* outputCount, std::size_t depth,
                                                     std::size_t* parsedNodes,
                                                     std::size_t* remainingValues) {
  for (const PdfValue& subVal : arr.items) {
    auto sub = PdfFunction::Parse(doc, subVal, depth + 1u, parsedNodes, remainingValues);
    if (!sub) {
      return Unexpected(sub.error());
    }
    if (*outputCount == 0u) {
      *outputCount = sub->outputCount();
    } else if (sub->outputCount() != *outputCount) {
      return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                      "Type 3 sub-function output count mismatch", 0u});
    }
    subFunctions->push_back(std::move(*sub));
  }
  return {};
}

Expected<void, AiImportError> ReadType3BoundsAndEncode(const PdfDocument& doc, const PdfDict& dict,
                                                       std::size_t subCount,
                                                       std::vector<double>* bounds,
                                                       std::vector<double>* stitchEncode,
                                                       std::size_t* remainingValues) {
  bool ok = true;
  bool limitExceeded = false;
  *bounds = ReadNumberArray(doc, dict.find("Bounds"), &ok, remainingValues, &limitExceeded);
  *stitchEncode = ReadNumberArray(doc, dict.find("Encode"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (!ok || subCount == 0u || bounds->size() + 1u != subCount || !AreBoundsMonotonic(*bounds) ||
      stitchEncode->size() != subCount * 2u) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid Type 3 function bounds/encode", 0u});
  }
  return {};
}

Expected<void, AiImportError> ParseType3Fields(
    const PdfDocument& doc, const PdfDict& dict, std::size_t inputCount,
    std::vector<PdfFunction>* subFunctions, std::vector<double>* bounds,
    std::vector<double>* stitchEncode, std::size_t* outputCount, std::size_t depth,
    std::size_t* parsedNodes, std::size_t* remainingValues) {
  const PdfValue* funcsVal = dict.find("Functions");
  if (inputCount != 1u || funcsVal == nullptr) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid Type 3 function /Domain or /Functions", 0u});
  }
  auto resolvedFuncs = doc.resolve(*funcsVal);
  if (!resolvedFuncs || resolvedFuncs->asArray() == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Type 3 function missing /Functions", 0u});
  }
  if (auto ok = ParseType3SubFunctions(doc, *resolvedFuncs->asArray(), subFunctions, outputCount,
                                       depth, parsedNodes, remainingValues);
      !ok) {
    return ok;
  }
  return ReadType3BoundsAndEncode(doc, dict, subFunctions->size(), bounds, stitchEncode,
                                  remainingValues);
}

Expected<void, AiImportError> ParseType4Body(const PdfDocument& doc, const PdfValue& spec,
                                             std::size_t outputCount,
                                             std::vector<std::string>* psTokens) {
  if (outputCount == 0u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Type 4 function missing /Range", 0u});
  }
  auto stm = doc.resolveStream(spec);
  if (!stm || *stm == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Type 4 function missing stream", 0u});
  }
  auto decoded = doc.decodeStream(**stm);
  if (!decoded) {
    return Unexpected(decoded.error());
  }
  if (!ParsePsTokens(*decoded, psTokens, doc.limits())) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Invalid Type 4 PostScript calculator function", 0u});
  }
  return {};
}

Expected<AiColorSpace, AiImportError> ParseColorSpaceInternal(const PdfDocument& doc,
                                                              const PdfValue& spec,
                                                              const PdfDict& resources,
                                                              std::size_t depth, bool allowDefaults,
                                                              std::size_t* remainingValues);

const PdfValue* FindColorSpaceResource(const PdfDocument& doc, const PdfDict& resources,
                                       std::string_view name) {
  const PdfValue* csDictVal = resources.find("ColorSpace");
  if (csDictVal == nullptr) {
    return nullptr;
  }
  auto csDict = doc.resolveDict(*csDictVal);
  return (csDict && *csDict != nullptr) ? (*csDict)->find(name) : nullptr;
}

Expected<AiColorSpace, AiImportError> ResolveDeviceOrDefault(
    const PdfDocument& doc, std::string_view defaultName, AiColorSpaceKind fallbackKind,
    std::size_t expectedComponents, const PdfDict& resources, std::size_t depth, bool allowDefaults,
    std::size_t* remainingValues) {
  if (allowDefaults) {
    if (const PdfValue* defSpec = FindColorSpaceResource(doc, resources, defaultName);
        defSpec != nullptr) {
      auto resolved =
          ParseColorSpaceInternal(doc, *defSpec, resources, depth + 1u, false, remainingValues);
      if (resolved && resolved->componentCount == expectedComponents) {
        return resolved;
      }
      if (!resolved && resolved.error().code == AiImportErrorCode::LimitExceeded) {
        return resolved;
      }
    }
  }
  return AiColorSpace{.kind = fallbackKind, .componentCount = expectedComponents};
}

Expected<AiColorSpace, AiImportError> ParseNamedColorSpace(const PdfDocument& doc,
                                                           std::string_view name,
                                                           const PdfDict& resources,
                                                           std::size_t depth, bool allowDefaults,
                                                           std::size_t* remainingValues) {
  if (name == "DeviceGray" || name == "G") {
    return ResolveDeviceOrDefault(doc, "DefaultGray", AiColorSpaceKind::DeviceGray, 1u, resources,
                                  depth, allowDefaults, remainingValues);
  }
  if (name == "DeviceRGB" || name == "RGB") {
    return ResolveDeviceOrDefault(doc, "DefaultRGB", AiColorSpaceKind::DeviceRGB, 3u, resources,
                                  depth, allowDefaults, remainingValues);
  }
  if (name == "DeviceCMYK" || name == "CMYK") {
    return ResolveDeviceOrDefault(doc, "DefaultCMYK", AiColorSpaceKind::DeviceCMYK, 4u, resources,
                                  depth, allowDefaults, remainingValues);
  }
  if (const PdfValue* named = FindColorSpaceResource(doc, resources, name); named != nullptr) {
    return ParseColorSpaceInternal(doc, *named, resources, depth + 1u, allowDefaults,
                                   remainingValues);
  }
  return AiColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
}

Expected<AiColorSpace, AiImportError> ParseIccBasedColorSpace(const PdfDocument& doc,
                                                              const PdfArray& arr,
                                                              const PdfDict& resources,
                                                              std::size_t depth,
                                                              std::size_t* remainingValues) {
  if (arr.items.size() >= 2u) {
    if (auto dictRes = doc.resolveDict(arr.items[1]); dictRes && *dictRes != nullptr) {
      if (const PdfValue* alt = (*dictRes)->find("Alternate"); alt != nullptr) {
        return ParseColorSpaceInternal(doc, *alt, resources, depth + 1u, false, remainingValues);
      }
      if (auto nRes = ResolveRequiredInt(doc, **dictRes, "N", "Invalid ICC /N")) {
        if (*nRes == 3) {
          return AiColorSpace{.kind = AiColorSpaceKind::DeviceRGB, .componentCount = 3u};
        }
        if (*nRes == 4) {
          return AiColorSpace{.kind = AiColorSpaceKind::DeviceCMYK, .componentCount = 4u};
        }
      }
    }
  }
  return AiColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
}

Expected<void, AiImportError> ReadCalWhitePoint(const PdfDocument& doc, const PdfDict& dict,
                                                std::array<double, 3>* out,
                                                std::size_t* remainingValues) {
  bool ok = true;
  bool limitExceeded = false;
  const auto wp =
      ReadNumberArray(doc, dict.find("WhitePoint"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (ok && wp.size() == 3u && std::isfinite(wp[0]) && std::isfinite(wp[1]) &&
      std::isfinite(wp[2]) && wp[0] > 0.0 && wp[1] > 0.0 && wp[2] > 0.0) {
    *out = {wp[0], wp[1], wp[2]};
  }
  return {};
}

Expected<void, AiImportError> ReadCalMatrix(const PdfDocument& doc, const PdfDict& dict,
                                            std::array<double, 9>* out,
                                            std::size_t* remainingValues) {
  bool ok = true;
  bool limitExceeded = false;
  const auto mat = ReadNumberArray(doc, dict.find("Matrix"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (!ok || mat.size() != 9u) {
    return {};
  }
  for (double entry : mat) {
    if (!std::isfinite(entry)) {
      return {};
    }
  }
  for (std::size_t i = 0u; i < 9u; ++i) {
    (*out)[i] = mat[i];
  }
  return {};
}

Expected<void, AiImportError> ReadCalRgbGamma(const PdfDocument& doc, const PdfDict& dict,
                                              std::vector<double>* out,
                                              std::size_t* remainingValues) {
  bool ok = true;
  bool limitExceeded = false;
  const auto gamma = ReadNumberArray(doc, dict.find("Gamma"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (ok && gamma.size() == 3u) {
    *out = {std::max(0.01, gamma[0]), std::max(0.01, gamma[1]), std::max(0.01, gamma[2])};
  }
  return {};
}

Expected<AiColorSpace, AiImportError> ParseCalColorSpace(const PdfDocument& doc,
                                                         const PdfArray& arr, bool isRgb,
                                                         std::size_t* remainingValues) {
  AiColorSpace cs{.kind = isRgb ? AiColorSpaceKind::CalRGB : AiColorSpaceKind::CalGray,
                  .componentCount = isRgb ? 3u : 1u};
  if (arr.items.size() < 2u) {
    return cs;
  }
  auto dict = doc.resolveDict(arr.items[1]);
  if (!dict || *dict == nullptr) {
    return cs;
  }
  if (auto ok = ReadCalWhitePoint(doc, **dict, &cs.whitePoint, remainingValues); !ok) {
    return Unexpected(ok.error());
  }
  if (!isRgb) {
    if (auto g = ResolveRequiredFiniteDouble(doc, **dict, "Gamma", "Invalid /Gamma")) {
      cs.gamma[0] = std::max(0.01, *g);
    }
    return cs;
  }
  if (auto ok = ReadCalMatrix(doc, **dict, &cs.calMatrix, remainingValues); !ok) {
    return Unexpected(ok.error());
  }
  if (auto ok = ReadCalRgbGamma(doc, **dict, &cs.gamma, remainingValues); !ok) {
    return Unexpected(ok.error());
  }
  return cs;
}

bool IsNoneSeparationName(const PdfDocument& doc, const PdfValue& spec) {
  auto nameVal = doc.resolve(spec);
  return nameVal && nameVal->asName() != nullptr && *nameVal->asName() == "None";
}

Expected<AiColorSpace, AiImportError> ParseTintColorSpace(const PdfDocument& doc,
                                                          const PdfArray& arr,
                                                          const PdfDict& resources, bool isDeviceN,
                                                          std::size_t depth,
                                                          std::size_t* remainingValues) {
  if (arr.items.size() < 4u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Incomplete tint color space array", 0u});
  }
  std::size_t componentCount = 1u;
  bool isNoneSeparation = false;
  if (isDeviceN) {
    auto names = doc.resolve(arr.items[1]);
    if (!names || names->asArray() == nullptr || names->asArray()->items.empty()) {
      return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                      "Invalid /DeviceN colorant name array", 0u});
    }
    if (names->asArray()->items.size() > doc.limits().maxDeviceNColorants) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "/DeviceN colorant count exceeds limit", 0u});
    }
    componentCount = names->asArray()->items.size();
  } else {
    isNoneSeparation = IsNoneSeparationName(doc, arr.items[1]);
  }
  auto alt =
      ParseColorSpaceInternal(doc, arr.items[2], resources, depth + 1u, false, remainingValues);
  if (!alt) {
    return alt;
  }
  AiColorSpace cs;
  cs.kind = isDeviceN ? AiColorSpaceKind::DeviceN : AiColorSpaceKind::Separation;
  cs.componentCount = componentCount;
  cs.alternate.push_back(std::move(*alt));
  cs.isNoneSeparation = isNoneSeparation;
  if (!isNoneSeparation) {
    auto tintFn = PdfFunction::Parse(doc, arr.items[3], depth + 1u, nullptr, remainingValues);
    if (!tintFn) {
      return Unexpected(tintFn.error());
    }
    cs.tintTransform.push_back(std::move(*tintFn));
  }
  return cs;
}

Expected<std::vector<uint8_t>, AiImportError> LoadIndexedLookup(const PdfDocument& doc,
                                                                const PdfValue& lookupSpec) {
  auto stm = doc.resolveStream(lookupSpec);
  if (!stm) {
    return Unexpected(stm.error());
  }
  if (*stm != nullptr) {
    return doc.decodeStream(**stm);
  }
  auto lookupVal = doc.resolve(lookupSpec);
  if (!lookupVal || lookupVal->asString() == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid /Indexed lookup table", 0u});
  }
  return std::vector<uint8_t>(lookupVal->asString()->begin(), lookupVal->asString()->end());
}

Expected<AiColorSpace, AiImportError> ParseIndexedColorSpace(const PdfDocument& doc,
                                                             const PdfArray& arr,
                                                             const PdfDict& resources,
                                                             std::size_t depth,
                                                             std::size_t* remainingValues) {
  if (arr.items.size() < 4u) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Incomplete /Indexed color space", 0u});
  }
  auto base =
      ParseColorSpaceInternal(doc, arr.items[1], resources, depth + 1u, false, remainingValues);
  if (!base) {
    return base;
  }
  if (base->kind == AiColorSpaceKind::Indexed) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Nested /Indexed color space", 0u});
  }
  auto hivalVal = doc.resolve(arr.items[2]);
  if (!hivalVal || !hivalVal->asInt() || *hivalVal->asInt() < 0 || *hivalVal->asInt() > 255) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf, "Invalid /Indexed hival", 0u});
  }
  auto lookup = LoadIndexedLookup(doc, arr.items[3]);
  if (!lookup) {
    return Unexpected(lookup.error());
  }
  AiColorSpace cs;
  cs.kind = AiColorSpaceKind::Indexed;
  cs.componentCount = 1u;
  cs.hival = static_cast<int>(*hivalVal->asInt());
  cs.alternate.push_back(std::move(*base));
  cs.lookup = std::move(*lookup);
  return cs;
}

Expected<AiColorSpace, AiImportError> ParseArrayColorSpace(const PdfDocument& doc,
                                                           const PdfArray& arr,
                                                           const PdfDict& resources,
                                                           std::size_t depth, bool allowDefaults,
                                                           std::size_t* remainingValues) {
  auto kindVal = doc.resolve(arr.items[0]);
  if (!kindVal || kindVal->asName() == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid PDF color space array", 0u});
  }
  const std::string& kind = *kindVal->asName();
  if (kind == "DeviceGray") {
    return ResolveDeviceOrDefault(doc, "DefaultGray", AiColorSpaceKind::DeviceGray, 1u, resources,
                                  depth, allowDefaults, remainingValues);
  }
  if (kind == "DeviceRGB") {
    return ResolveDeviceOrDefault(doc, "DefaultRGB", AiColorSpaceKind::DeviceRGB, 3u, resources,
                                  depth, allowDefaults, remainingValues);
  }
  if (kind == "DeviceCMYK") {
    return ResolveDeviceOrDefault(doc, "DefaultCMYK", AiColorSpaceKind::DeviceCMYK, 4u, resources,
                                  depth, allowDefaults, remainingValues);
  }
  if (IsOneOf(kind, {"CalGray", "CalRGB"})) {
    return ParseCalColorSpace(doc, arr, kind == "CalRGB", remainingValues);
  }
  if (kind == "ICCBased") {
    return ParseIccBasedColorSpace(doc, arr, resources, depth, remainingValues);
  }
  if (IsOneOf(kind, {"Separation", "DeviceN"})) {
    return ParseTintColorSpace(doc, arr, resources, kind == "DeviceN", depth, remainingValues);
  }
  if (kind == "Indexed") {
    return ParseIndexedColorSpace(doc, arr, resources, depth, remainingValues);
  }
  return AiColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
}

RgbColor EvaluateIndexedColor(const AiColorSpace& space, double rawOperand,
                              const AiImportLimits& limits) {
  if (space.alternate.empty() || space.lookup.empty()) {
    return RgbColor{};
  }
  const double clamped = std::isfinite(rawOperand)
                             ? std::clamp(rawOperand, 0.0, static_cast<double>(space.hival))
                             : 0.0;
  const std::size_t idx = static_cast<std::size_t>(std::lround(clamped));
  const std::size_t nComp = space.alternate[0].componentCount;
  if (nComp == 0u || idx > space.lookup.size() / nComp ||
      space.lookup.size() - idx * nComp < nComp) {
    return RgbColor{};
  }
  std::vector<double> decoded(nComp, 0.0);
  for (std::size_t i = 0u; i < nComp; ++i) {
    decoded[i] = static_cast<double>(space.lookup[idx * nComp + i]) / 255.0;
  }
  return EvaluateColor(space.alternate[0], decoded, limits);
}

}  // namespace

std::string RgbColor::toHexString() const {
  std::string out = "#000000";
  const std::array<double, 3> ch = {Clamp01(r), Clamp01(g), Clamp01(b)};
  for (std::size_t i = 0u; i < 3u; ++i) {
    const int clamped = std::clamp(static_cast<int>(std::lround(ch[i] * 255.0)), 0, 255);
    out[1u + i * 2u] = kHexDigits[(clamped >> 4) & 0xF];
    out[2u + i * 2u] = kHexDigits[clamped & 0xF];
  }
  return out;
}

RgbColor GrayToRgb(double gray) {
  const double g = Clamp01(gray);
  return RgbColor{.r = g, .g = g, .b = g};
}

RgbColor ClampRgb(double r, double g, double b) {
  return RgbColor{.r = Clamp01(r), .g = Clamp01(g), .b = Clamp01(b)};
}

RgbColor CmykToRgb(double c, double m, double y, double k) {
  const double cc = Clamp01(c);
  const double mm = Clamp01(m);
  const double yy = Clamp01(y);
  const double kk = Clamp01(k);
  return RgbColor{
      .r = (1.0 - cc) * (1.0 - kk),
      .g = (1.0 - mm) * (1.0 - kk),
      .b = (1.0 - yy) * (1.0 - kk),
  };
}

namespace {

struct SampleGridCoords {
  std::vector<std::size_t> lo;
  std::vector<std::size_t> hi;
  std::vector<double> frac;
  std::vector<std::size_t> strides;
};

std::optional<SampleGridCoords> ComputeSampleGridCoords(std::span<const double> x,
                                                        const std::vector<double>& domain,
                                                        const std::vector<int>& sizes,
                                                        const std::vector<double>& encode) {
  const std::size_t m = sizes.size();
  SampleGridCoords grid;
  grid.lo.resize(m);
  grid.hi.resize(m);
  grid.frac.resize(m);
  grid.strides.resize(m);
  std::size_t stride = 1u;
  for (std::size_t i = 0u; i < m; ++i) {
    const double d0 = domain[2u * i];
    const double d1 = domain[2u * i + 1u];
    const double e0 = encode.size() >= 2u * (i + 1u) ? encode[2u * i] : 0.0;
    const double e1 =
        encode.size() >= 2u * (i + 1u) ? encode[2u * i + 1u] : static_cast<double>(sizes[i] - 1);
    const double raw = (d1 == d0) ? e0 : (e0 + (x[i] - d0) * (e1 - e0) / (d1 - d0));
    const double clamped =
        std::isfinite(raw) ? std::clamp(raw, 0.0, static_cast<double>(sizes[i] - 1)) : 0.0;
    const double base = std::floor(clamped);
    grid.lo[i] = static_cast<std::size_t>(base);
    grid.hi[i] = std::min(grid.lo[i] + 1u, static_cast<std::size_t>(sizes[i] - 1));
    grid.frac[i] = grid.lo[i] == grid.hi[i] ? 0.0 : (clamped - base);
    grid.strides[i] = stride;
    const std::size_t dim = static_cast<std::size_t>(sizes[i]);
    if (dim > std::numeric_limits<std::size_t>::max() / stride) {
      return std::nullopt;
    }
    stride *= dim;
  }
  return grid;
}

double EvalMultilinearSample(const SampleGridCoords& grid, std::size_t outputIdx,
                             std::size_t outputCount, int bitsPerSample, double maxSample,
                             const std::vector<uint8_t>& samples) {
  const std::size_t m = grid.lo.size();
  const std::size_t cornerCount = std::size_t{1} << m;
  double sum = 0.0;
  for (std::size_t mask = 0u; mask < cornerCount; ++mask) {
    double weight = 1.0;
    std::size_t flatIndex = 0u;
    for (std::size_t i = 0u; i < m; ++i) {
      const bool useHi = ((mask >> i) & 1u) != 0u;
      weight *= useHi ? grid.frac[i] : (1.0 - grid.frac[i]);
      flatIndex += (useHi ? grid.hi[i] : grid.lo[i]) * grid.strides[i];
    }
    if (weight <= 0.0 ||
        (outputCount > 0u && flatIndex > std::numeric_limits<std::size_t>::max() / outputCount)) {
      continue;
    }
    const std::size_t baseIdx = flatIndex * outputCount;
    if (baseIdx > std::numeric_limits<std::size_t>::max() - outputIdx) {
      continue;
    }
    const std::size_t rawSample = ReadSampleBits(samples, baseIdx + outputIdx, bitsPerSample);
    sum += weight * (static_cast<double>(rawSample) / maxSample);
  }
  return sum;
}

std::vector<double> EvalSampledType0(const std::vector<double>& x,
                                     const std::vector<double>& domain,
                                     const std::vector<double>& range,
                                     const std::vector<int>& sizes, int bitsPerSample,
                                     const std::vector<double>& encode,
                                     const std::vector<double>& decode,
                                     const std::vector<uint8_t>& samples, std::size_t outputCount) {
  // SPEC: PDF Type 0 /Order 1 uses multilinear interpolation across all input dimensions.
  const std::optional<SampleGridCoords> grid = ComputeSampleGridCoords(x, domain, sizes, encode);
  if (!grid.has_value() || sizes.size() > 8u) {
    return std::vector<double>(outputCount, 0.0);
  }
  const double maxSample = static_cast<double>((std::uint64_t{1} << bitsPerSample) - 1u);
  std::vector<double> result(outputCount, 0.0);
  for (std::size_t j = 0u; j < outputCount; ++j) {
    const double interp =
        EvalMultilinearSample(*grid, j, outputCount, bitsPerSample, maxSample, samples);
    const double dec0 = decode.size() >= 2u * (j + 1u) ? decode[2u * j] : range[2u * j];
    const double dec1 = decode.size() >= 2u * (j + 1u) ? decode[2u * j + 1u] : range[2u * j + 1u];
    result[j] = dec0 + interp * (dec1 - dec0);
  }
  return result;
}

std::vector<double> EvalExponentialType2(double tInput, const std::vector<double>& c0,
                                         const std::vector<double>& c1, double exponent) {
  // SPEC: PDF 32000-1 §7.10.3 allows negative inputs when /N is an integer; guard non-integer
  // exponents and 0^<=0 against NaN/Inf.
  double t = 0.0;
  if (tInput < 0.0 && std::floor(exponent) != exponent) {
    t = 0.0;
  } else if (tInput == 0.0 && exponent <= 0.0) {
    t = (exponent == 0.0) ? 1.0 : 0.0;
  } else {
    t = std::pow(tInput, exponent);
    if (!std::isfinite(t)) {
      t = 0.0;
    }
  }
  std::vector<double> result(c0.size(), 0.0);
  for (std::size_t i = 0u; i < c0.size(); ++i) {
    result[i] = c0[i] + t * (c1[i] - c0[i]);
  }
  return result;
}

std::vector<double> EvalStitchingType3(double tInput, const std::vector<double>& domain,
                                       const std::vector<double>& bounds,
                                       const std::vector<double>& stitchEncode,
                                       const std::vector<PdfFunction>& subFunctions,
                                       const AiImportLimits& limits) {
  std::size_t idx = 0u;
  while (idx < bounds.size() && tInput >= bounds[idx]) {
    ++idx;
  }
  const double d0 = idx == 0u ? domain[0] : bounds[idx - 1u];
  const double d1 = idx == bounds.size() ? domain[1] : bounds[idx];
  const double e0 = stitchEncode[idx * 2u];
  const double e1 = stitchEncode[idx * 2u + 1u];
  const std::array<double, 1> subIn = {d1 == d0 ? e0
                                                : (e0 + (tInput - d0) * (e1 - e0) / (d1 - d0))};
  return subFunctions[idx].evaluate(subIn, limits);
}

Expected<void, AiImportError> ParseFunctionDomainAndRange(
    const PdfDocument& doc, const PdfDict& dict, std::vector<double>* domain,
    std::vector<double>* range, std::size_t* outputCount, std::size_t* remainingValues) {
  bool ok = true;
  bool limitExceeded = false;
  *domain = ReadNumberArray(doc, dict.find("Domain"), &ok, remainingValues, &limitExceeded);
  *range = ReadNumberArray(doc, dict.find("Range"), &ok, remainingValues, &limitExceeded);
  if (limitExceeded) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function value budget exceeded", 0u});
  }
  if (!ok || domain->empty() || domain->size() % 2u != 0u || range->size() % 2u != 0u) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "PDF function missing valid /Domain or /Range", 0u});
  }
  *outputCount = range->size() / 2u;
  return {};
}

Expected<void, AiImportError> ParseFunctionByType(
    const PdfDocument& doc, const PdfValue& spec, const PdfDict& dict, int type,
    std::vector<int>* sizes, int* bitsPerSample, std::vector<double>* encode,
    std::vector<double>* decode, std::vector<uint8_t>* samples, std::vector<double>* c0,
    std::vector<double>* c1, double* exponent, std::vector<PdfFunction>* subFunctions,
    std::vector<double>* bounds, std::vector<double>* stitchEncode,
    std::vector<std::string>* psTokens, std::size_t inputCount, std::size_t* outputCount,
    std::size_t depth, std::size_t* nodeCounter, std::size_t* remainingValues) {
  if (type == 0) {
    return ParseType0Fields(doc, spec, dict, sizes, bitsPerSample, encode, decode, samples,
                            inputCount, *outputCount, remainingValues);
  }
  if (type == 2) {
    return ParseType2Fields(doc, dict, inputCount, c0, c1, exponent, outputCount, remainingValues);
  }
  if (type == 3) {
    return ParseType3Fields(doc, dict, inputCount, subFunctions, bounds, stitchEncode, outputCount,
                            depth, nodeCounter, remainingValues);
  }
  if (type == 4) {
    return ParseType4Body(doc, spec, *outputCount, psTokens);
  }
  return Unexpected(
      AiImportError{AiImportErrorCode::MalformedPdf, "Unsupported PDF function type", 0u});
}

RgbColor EvaluateTintColor(const AiColorSpace& space, std::span<const double> components,
                           const AiImportLimits& limits) {
  if (space.alternate.empty() || space.tintTransform.empty()) {
    return RgbColor{};
  }
  return EvaluateColor(space.alternate[0], space.tintTransform[0].evaluate(components, limits),
                       limits);
}

Expected<int, AiImportError> ResolveFunctionType(const PdfDocument& doc, const PdfDict& dict) {
  auto typeInt =
      ResolveRequiredInt(doc, dict, "FunctionType", "PDF function missing /FunctionType");
  if (!typeInt) {
    return Unexpected(typeInt.error());
  }
  if (*typeInt < 0 || *typeInt > 4) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Unsupported PDF function type", 0u});
  }
  return static_cast<int>(*typeInt);
}

std::array<double, 3> Mul3x3(const std::array<double, 9>& m, const std::array<double, 3>& v) {
  return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
          m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

double LinearToSrgb(double linear) {
  const double c = Clamp01(linear);
  return c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

RgbColor XyzToSrgb(const std::array<double, 3>& xyz, const std::array<double, 3>& whitePoint) {
  constexpr std::array<double, 3> kD65 = {0.95047, 1.0, 1.08883};
  constexpr std::array<double, 9> kBradford = {
      0.8951000, 0.2664000, -0.1614000, -0.7502000, 1.7135000,
      0.0367000, 0.0389000, -0.0685000, 1.0296000,
  };
  constexpr std::array<double, 9> kBradfordInv = {
      0.9869929, -0.1470543, 0.1599627, 0.4323053, 0.5183603,
      0.0492912, -0.0085287, 0.0400428, 0.9684867,
  };
  constexpr std::array<double, 9> kXyzToLinearSrgb = {
      3.2404542, -1.5371385, -0.4985314, -0.9692660, 1.8760108,
      0.0415560, 0.0556434,  -0.2040259, 1.0572252,
  };
  std::array<double, 3> adapted = xyz;
  if (std::abs(whitePoint[0] - kD65[0]) > 1e-6 || std::abs(whitePoint[1] - kD65[1]) > 1e-6 ||
      std::abs(whitePoint[2] - kD65[2]) > 1e-6) {
    const std::array<double, 3> src = Mul3x3(kBradford, whitePoint);
    const std::array<double, 3> dst = Mul3x3(kBradford, kD65);
    const std::array<double, 3> lms = Mul3x3(kBradford, xyz);
    if (std::abs(src[0]) > 1e-9 && std::abs(src[1]) > 1e-9 && std::abs(src[2]) > 1e-9) {
      adapted = Mul3x3(kBradfordInv, {lms[0] * (dst[0] / src[0]), lms[1] * (dst[1] / src[1]),
                                      lms[2] * (dst[2] / src[2])});
    }
  }
  const std::array<double, 3> lin = Mul3x3(kXyzToLinearSrgb, adapted);
  return ClampRgb(LinearToSrgb(lin[0]), LinearToSrgb(lin[1]), LinearToSrgb(lin[2]));
}

RgbColor EvaluateCalGray(const AiColorSpace& space, double a) {
  // SPEC: PDF 32000-1 §8.6.5.2 maps CalGray through WhitePoint * A^G into CIE XYZ.
  const double ag = std::pow(Clamp01(a), space.gamma[0]);
  return XyzToSrgb({space.whitePoint[0] * ag, space.whitePoint[1] * ag, space.whitePoint[2] * ag},
                   space.whitePoint);
}

RgbColor EvaluateCalRgb(const AiColorSpace& space, double a, double b, double c) {
  // SPEC: PDF 32000-1 §8.6.5.3 stores /Matrix column-major as [XA YA ZA XB YB ZB XC YC ZC].
  const double ag = std::pow(Clamp01(a), space.gamma[0]);
  const double bg = std::pow(Clamp01(b), space.gamma[1]);
  const double cg = std::pow(Clamp01(c), space.gamma[2]);
  const auto& m = space.calMatrix;
  return XyzToSrgb({m[0] * ag + m[3] * bg + m[6] * cg, m[1] * ag + m[4] * bg + m[7] * cg,
                    m[2] * ag + m[5] * bg + m[8] * cg},
                   space.whitePoint);
}

Expected<AiColorSpace, AiImportError> ParseColorSpaceInternal(const PdfDocument& doc,
                                                              const PdfValue& spec,
                                                              const PdfDict& resources,
                                                              std::size_t depth, bool allowDefaults,
                                                              std::size_t* remainingValues) {
  if (depth > doc.limits().maxNestingDepth) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "PDF color space nesting exceeds limit", 0u});
  }
  auto resolved = doc.resolve(spec);
  if (!resolved) {
    return Unexpected(resolved.error());
  }
  if (const std::string* name = resolved->asName()) {
    return ParseNamedColorSpace(doc, *name, resources, depth, allowDefaults, remainingValues);
  }
  const PdfArray* arr = resolved->asArray();
  if (arr == nullptr || arr->items.empty()) {
    return AiColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
  }
  return ParseArrayColorSpace(doc, *arr, resources, depth, allowDefaults, remainingValues);
}

}  // namespace

Expected<PdfFunction, AiImportError> PdfFunction::Parse(const PdfDocument& doc,
                                                        const PdfValue& spec, std::size_t depth,
                                                        std::size_t* parsedNodes,
                                                        std::size_t* remainingValues) {
  std::size_t localNodes = 0u;
  std::size_t* nodeCounter = parsedNodes != nullptr ? parsedNodes : &localNodes;
  if (depth > doc.limits().maxNestingDepth || ++(*nodeCounter) > doc.limits().maxFunctionNodes) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PDF function tree exceeds limit", 0u});
  }
  if (auto ok = ChargeFunctionValues(remainingValues, 16u); !ok) {
    return Unexpected(ok.error());
  }
  auto dictRes = doc.resolveDict(spec);
  if (!dictRes || *dictRes == nullptr) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid PDF function dictionary", 0u});
  }
  auto typeInt = ResolveFunctionType(doc, **dictRes);
  if (!typeInt) {
    return Unexpected(typeInt.error());
  }
  PdfFunction fn;
  fn.type_ = *typeInt;
  if (auto ok = ParseFunctionDomainAndRange(doc, **dictRes, &fn.domain_, &fn.range_,
                                            &fn.outputCount_, remainingValues);
      !ok) {
    return Unexpected(ok.error());
  }
  auto status = ParseFunctionByType(doc, spec, **dictRes, fn.type_, &fn.sizes_, &fn.bitsPerSample_,
                                    &fn.encode_, &fn.decode_, &fn.samples_, &fn.c0_, &fn.c1_,
                                    &fn.exponent_, &fn.subFunctions_, &fn.bounds_,
                                    &fn.stitchEncode_, &fn.psTokens_, fn.domain_.size() / 2u,
                                    &fn.outputCount_, depth, nodeCounter, remainingValues);
  return status ? Expected<PdfFunction, AiImportError>(std::move(fn)) : Unexpected(status.error());
}

std::vector<double> PdfFunction::evaluate(std::span<const double> inputs,
                                          const AiImportLimits& limits) const {
  const std::size_t m = domain_.size() / 2u;
  if (inputs.size() < m) {
    return std::vector<double>(outputCount_, 0.0);
  }
  const std::vector<double> x = ClampToPairs(
      std::vector<double>(inputs.begin(), inputs.begin() + static_cast<std::ptrdiff_t>(m)),
      domain_);
  std::vector<double> result;
  if (type_ == 0) {
    result = EvalSampledType0(x, domain_, range_, sizes_, bitsPerSample_, encode_, decode_,
                              samples_, outputCount_);
  } else if (type_ == 2) {
    result = EvalExponentialType2(x[0], c0_, c1_, exponent_);
  } else if (type_ == 3) {
    result = EvalStitchingType3(x[0], domain_, bounds_, stitchEncode_, subFunctions_, limits);
  } else if (type_ == 4) {
    result = EvalPostScriptCalculator(psTokens_, x, limits);
    result.resize(outputCount_, 0.0);
  }
  if (!range_.empty()) {
    result.resize(std::min(result.size(), outputCount_));
    result = ClampToPairs(std::move(result), range_);
  }
  return result;
}

Expected<AiColorSpace, AiImportError> ParseColorSpace(const PdfDocument& doc, const PdfValue& spec,
                                                      const PdfDict& resources, std::size_t depth,
                                                      std::size_t* remainingFunctionValues) {
  return ParseColorSpaceInternal(doc, spec, resources, depth, true, remainingFunctionValues);
}

RgbColor EvaluateColor(const AiColorSpace& space, std::span<const double> components,
                       const AiImportLimits& limits) {
  auto at = [&](std::size_t idx) -> double {
    return idx < components.size() ? components[idx] : 0.0;
  };
  switch (space.kind) {
    case AiColorSpaceKind::DeviceGray: return GrayToRgb(at(0));
    case AiColorSpaceKind::CalGray: return EvaluateCalGray(space, at(0));
    case AiColorSpaceKind::DeviceRGB: return ClampRgb(at(0), at(1), at(2));
    case AiColorSpaceKind::CalRGB: return EvaluateCalRgb(space, at(0), at(1), at(2));
    case AiColorSpaceKind::DeviceCMYK: return CmykToRgb(at(0), at(1), at(2), at(3));
    case AiColorSpaceKind::Separation:
    case AiColorSpaceKind::DeviceN: return EvaluateTintColor(space, components, limits);
    case AiColorSpaceKind::Indexed: return EvaluateIndexedColor(space, at(0), limits);
  }
  return RgbColor{};
}

}  // namespace donner::editor::ai_import
