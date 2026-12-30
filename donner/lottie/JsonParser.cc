#include "donner/lottie/JsonParser.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/Utf8.h"

namespace donner::lottie {
namespace {

bool IsWhitespace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool IsDigit(char ch) {
  return ch >= '0' && ch <= '9';
}

std::optional<std::uint32_t> ParseHexDigit(char ch) {
  if (ch >= '0' && ch <= '9') {
    return static_cast<std::uint32_t>(ch - '0');
  }
  if (ch >= 'a' && ch <= 'f') {
    return static_cast<std::uint32_t>(ch - 'a' + 10);
  }
  if (ch >= 'A' && ch <= 'F') {
    return static_cast<std::uint32_t>(ch - 'A' + 10);
  }
  return std::nullopt;
}

std::optional<char> MapSimpleEscape(char esc) {
  switch (esc) {
    case '"': return '"';
    case '\\': return '\\';
    case '/': return '/';
    case 'b': return '\b';
    case 'f': return '\f';
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    default: return std::nullopt;
  }
}

class IterativeJsonParser {
public:
  IterativeJsonParser(std::string_view input, const JsonLimits& limits)
      : input_(input), limits_(limits) {}

  JsonResult parse() {
    if (input_.size() > limits_.maxBytes) {
      return makeError(JsonError::Code::InputTooLarge, "JSON input exceeds maximum byte size");
    }
    skipWhitespace();
    if (pos_ >= input_.size()) {
      return makeError(JsonError::Code::SyntaxError, "JSON input is empty");
    }
    if (std::optional<JsonError> error = startValue()) {
      return *error;
    }
    if (std::optional<JsonError> error = drainFrames()) {
      return *error;
    }
    skipWhitespace();
    if (pos_ != input_.size()) {
      return makeError(JsonError::Code::TrailingData, "Unexpected trailing data after JSON value");
    }
    if (!root_.has_value()) {
      return makeError(JsonError::Code::SyntaxError, "Missing JSON root value");
    }
    return std::move(*root_);
  }

private:
  struct Frame {
    enum class Kind : std::uint8_t { Array, Object };
    enum class State : std::uint8_t {
      ExpectFirstOrClose,
      ExpectValue,
      ExpectCommaOrClose,
      ExpectColon,
    };

    Kind kind;
    State state = State::ExpectFirstOrClose;
    std::string pendingKey;
    JsonValue container;
  };

  std::optional<JsonError> drainFrames() {
    while (!frames_.empty()) {
      Frame& top = frames_.back();
      skipWhitespace();
      std::optional<JsonError> error =
          (top.kind == Frame::Kind::Array) ? stepArray(top) : stepObject(top);
      if (error.has_value()) {
        return error;
      }
    }
    return std::nullopt;
  }

  JsonError makeError(JsonError::Code code, std::string message) const {
    return JsonError{code, std::move(message), pos_};
  }

  void skipWhitespace() {
    while (pos_ < input_.size() && IsWhitespace(input_[pos_])) {
      ++pos_;
    }
  }

  std::optional<JsonError> countNode() {
    if (nodesParsed_ >= limits_.maxNodes) {
      return makeError(JsonError::Code::TooManyNodes, "JSON exceeds maximum node count");
    }
    ++nodesParsed_;
    return std::nullopt;
  }

  std::optional<JsonError> attachValue(JsonValue value) {
    if (frames_.empty()) {
      root_ = std::move(value);
      return std::nullopt;
    }
    Frame& top = frames_.back();
    if (top.kind == Frame::Kind::Array) {
      JsonValue::Array* array = top.container.asArray();
      if (array->size() >= limits_.maxArrayElements) {
        return makeError(JsonError::Code::TooManyArrayElements,
                         "JSON array exceeds maximum element count");
      }
      array->push_back(std::move(value));
      top.state = Frame::State::ExpectCommaOrClose;
      return std::nullopt;
    }
    JsonValue::Object* object = top.container.asObject();
    if (object->size() >= limits_.maxObjectMembers) {
      return makeError(JsonError::Code::TooManyObjectMembers,
                       "JSON object exceeds maximum member count");
    }
    object->push_back(JsonValue::Member{std::move(top.pendingKey), std::move(value)});
    top.pendingKey.clear();
    top.state = Frame::State::ExpectCommaOrClose;
    return std::nullopt;
  }

  std::optional<JsonError> closeTopFrame() {
    JsonValue completed = std::move(frames_.back().container);
    frames_.pop_back();
    return attachValue(std::move(completed));
  }

  std::optional<JsonError> pushContainer(Frame::Kind kind) {
    if (frames_.size() >= limits_.maxDepth) {
      return makeError(JsonError::Code::NestingTooDeep, "JSON nesting exceeds maximum depth");
    }
    ++pos_;
    JsonValue container = (kind == Frame::Kind::Array) ? JsonValue(JsonValue::Array{})
                                                       : JsonValue(JsonValue::Object{});
    frames_.push_back(Frame{
        .kind = kind,
        .state = Frame::State::ExpectFirstOrClose,
        .container = std::move(container),
    });
    return std::nullopt;
  }

  std::optional<JsonError> startScalar(char ch) {
    if (ch == '"') {
      std::string decoded;
      if (std::optional<JsonError> error = parseString(decoded)) {
        return error;
      }
      return attachValue(JsonValue(std::move(decoded)));
    }
    if (ch == 't') {
      return parseLiteral("true", JsonValue(true));
    }
    if (ch == 'f') {
      return parseLiteral("false", JsonValue(false));
    }
    if (ch == 'n') {
      return parseLiteral("null", JsonValue());
    }
    if (ch == '-' || IsDigit(ch)) {
      double number = 0.0;
      if (std::optional<JsonError> error = parseNumber(number)) {
        return error;
      }
      return attachValue(JsonValue(number));
    }
    return makeError(JsonError::Code::SyntaxError, "Unexpected token in JSON input");
  }

  std::optional<JsonError> startValue() {
    if (std::optional<JsonError> error = countNode()) {
      return error;
    }
    if (pos_ >= input_.size()) {
      return makeError(JsonError::Code::SyntaxError, "Unexpected end of JSON input");
    }
    const char ch = input_[pos_];
    if (ch == '[') {
      return pushContainer(Frame::Kind::Array);
    }
    if (ch == '{') {
      return pushContainer(Frame::Kind::Object);
    }
    return startScalar(ch);
  }

  std::optional<JsonError> stepArray(Frame& top) {
    if (pos_ >= input_.size()) {
      return makeError(JsonError::Code::SyntaxError, "Unterminated JSON array");
    }
    const char ch = input_[pos_];
    if (top.state == Frame::State::ExpectFirstOrClose && ch == ']') {
      ++pos_;
      return closeTopFrame();
    }
    if (top.state == Frame::State::ExpectCommaOrClose) {
      if (ch == ']') {
        ++pos_;
        return closeTopFrame();
      }
      if (ch == ',') {
        ++pos_;
        top.state = Frame::State::ExpectValue;
        return std::nullopt;
      }
      return makeError(JsonError::Code::SyntaxError, "Expected ',' or ']' in JSON array");
    }
    return startValue();
  }

  std::optional<JsonError> readObjectKey(Frame& top) {
    if (pos_ >= input_.size() || input_[pos_] != '"') {
      return makeError(JsonError::Code::SyntaxError, "Expected quoted key in JSON object");
    }
    if (std::optional<JsonError> error = parseString(top.pendingKey)) {
      return error;
    }
    top.state = Frame::State::ExpectColon;
    return std::nullopt;
  }

  std::optional<JsonError> stepObjectAfterValue(Frame& top, char ch) {
    if (ch == '}') {
      ++pos_;
      return closeTopFrame();
    }
    if (ch != ',') {
      return makeError(JsonError::Code::SyntaxError, "Expected ',' or '}' in JSON object");
    }
    ++pos_;
    skipWhitespace();
    return readObjectKey(top);
  }

  std::optional<JsonError> stepObject(Frame& top) {
    if (pos_ >= input_.size()) {
      return makeError(JsonError::Code::SyntaxError, "Unterminated JSON object");
    }
    const char ch = input_[pos_];
    if (top.state == Frame::State::ExpectFirstOrClose) {
      if (ch == '}') {
        ++pos_;
        return closeTopFrame();
      }
      return readObjectKey(top);
    }
    if (top.state == Frame::State::ExpectColon) {
      if (ch != ':') {
        return makeError(JsonError::Code::SyntaxError, "Expected ':' after JSON object key");
      }
      ++pos_;
      top.state = Frame::State::ExpectValue;
      return std::nullopt;
    }
    if (top.state == Frame::State::ExpectCommaOrClose) {
      return stepObjectAfterValue(top, ch);
    }
    return startValue();
  }

  std::optional<JsonError> parseLiteral(std::string_view literal, JsonValue value) {
    if (input_.substr(pos_, literal.size()) != literal) {
      return makeError(JsonError::Code::SyntaxError, "Invalid JSON literal");
    }
    pos_ += literal.size();
    return attachValue(std::move(value));
  }

  std::optional<JsonError> appendStringByte(std::string& out, char byte) {
    if (out.size() >= limits_.maxStringBytes) {
      return makeError(JsonError::Code::StringTooLong, "JSON string exceeds maximum length");
    }
    if (totalStringBytes_ >= limits_.maxTotalStringBytes) {
      return makeError(JsonError::Code::TotalStringsTooLarge,
                       "JSON strings exceed total byte budget");
    }
    out.push_back(byte);
    ++totalStringBytes_;
    return std::nullopt;
  }

  std::optional<JsonError> appendCodepoint(std::string& out, char32_t codepoint) {
    char encoded[4];
    char* end = Utf8::Append(codepoint, encoded);
    for (char* p = encoded; p != end; ++p) {
      if (std::optional<JsonError> error = appendStringByte(out, *p)) {
        return error;
      }
    }
    return std::nullopt;
  }

  std::optional<std::uint16_t> parseHexQuad() {
    if (pos_ + 4 > input_.size()) {
      return std::nullopt;
    }
    std::uint16_t value = 0;
    for (int i = 0; i < 4; ++i) {
      const std::optional<std::uint32_t> digit = ParseHexDigit(input_[pos_ + i]);
      if (!digit.has_value()) {
        return std::nullopt;
      }
      value = static_cast<std::uint16_t>((value << 4) | *digit);
    }
    pos_ += 4;
    return value;
  }

  std::optional<JsonError> decodeSurrogatePair(std::uint16_t high, char32_t& outCodepoint) {
    if (pos_ + 2 > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
      return makeError(JsonError::Code::InvalidUtf8, "Unpaired UTF-16 high surrogate");
    }
    pos_ += 2;
    const std::optional<std::uint16_t> low = parseHexQuad();
    if (!low.has_value() || *low < 0xDC00u || *low > 0xDFFFu) {
      return makeError(JsonError::Code::InvalidUtf8, "Invalid UTF-16 low surrogate");
    }
    outCodepoint = 0x10000u + ((static_cast<char32_t>(high - 0xD800u) << 10) |
                               static_cast<char32_t>(*low - 0xDC00u));
    return std::nullopt;
  }

  std::optional<JsonError> parseUnicodeEscape(std::string& out) {
    const std::optional<std::uint16_t> first = parseHexQuad();
    if (!first.has_value()) {
      return makeError(JsonError::Code::SyntaxError, "Invalid \\u escape sequence");
    }
    char32_t codepoint = *first;
    if (*first >= 0xD800u && *first <= 0xDBFFu) {
      if (std::optional<JsonError> error = decodeSurrogatePair(*first, codepoint)) {
        return error;
      }
    } else if (*first >= 0xDC00u && *first <= 0xDFFFu) {
      return makeError(JsonError::Code::InvalidUtf8, "Unpaired UTF-16 low surrogate");
    }
    if (!Utf8::IsValidCodepoint(codepoint)) {
      return makeError(JsonError::Code::InvalidUtf8, "Invalid Unicode codepoint");
    }
    return appendCodepoint(out, codepoint);
  }

  std::optional<JsonError> parseEscapeSequence(std::string& out) {
    ++pos_;
    if (pos_ >= input_.size()) {
      return makeError(JsonError::Code::SyntaxError, "Unterminated escape sequence");
    }
    const char esc = input_[pos_++];
    if (esc == 'u') {
      return parseUnicodeEscape(out);
    }
    const std::optional<char> mapped = MapSimpleEscape(esc);
    if (!mapped.has_value()) {
      return makeError(JsonError::Code::SyntaxError, "Invalid escape character in string");
    }
    return appendStringByte(out, *mapped);
  }

  std::optional<JsonError> parseUtf8Sequence(std::string& out) {
    const std::string_view remaining =
        input_.substr(pos_, std::min<std::size_t>(input_.size() - pos_, 4u));
    const auto [codepoint, seqLen] = Utf8::NextCodepoint(remaining);
    if (seqLen <= 0 || seqLen > static_cast<int>(remaining.size()) ||
        (codepoint == Utf8::kUnicodeReplacementCharacter && seqLen == 1)) {
      return makeError(JsonError::Code::InvalidUtf8, "Invalid UTF-8 byte sequence in string");
    }
    for (int i = 0; i < seqLen; ++i) {
      if (std::optional<JsonError> error = appendStringByte(out, input_[pos_ + i])) {
        return error;
      }
    }
    pos_ += static_cast<std::size_t>(seqLen);
    return std::nullopt;
  }

  std::optional<JsonError> parseString(std::string& out) {
    out.clear();
    if (pos_ >= input_.size() || input_[pos_] != '"') {
      return makeError(JsonError::Code::SyntaxError, "Expected '\"'");
    }
    ++pos_;
    while (pos_ < input_.size()) {
      const unsigned char ch = static_cast<unsigned char>(input_[pos_]);
      if (ch == '"') {
        ++pos_;
        return std::nullopt;
      }
      if (ch < 0x20u) {
        return makeError(JsonError::Code::SyntaxError, "Unescaped control character in string");
      }
      std::optional<JsonError> error;
      if (ch == '\\') {
        error = parseEscapeSequence(out);
      } else if (ch < 0x80u) {
        ++pos_;
        error = appendStringByte(out, static_cast<char>(ch));
      } else {
        error = parseUtf8Sequence(out);
      }
      if (error.has_value()) {
        return error;
      }
    }
    return makeError(JsonError::Code::SyntaxError, "Unterminated JSON string");
  }

  void consumeDigits() {
    while (pos_ < input_.size() && IsDigit(input_[pos_])) {
      ++pos_;
    }
  }

  std::optional<JsonError> scanIntegerPart() {
    if (pos_ < input_.size() && input_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= input_.size() || !IsDigit(input_[pos_])) {
      return makeError(JsonError::Code::InvalidNumber, "Expected digit in JSON number");
    }
    if (input_[pos_] == '0') {
      ++pos_;
      if (pos_ < input_.size() && IsDigit(input_[pos_])) {
        return makeError(JsonError::Code::InvalidNumber, "Leading zero in JSON number");
      }
      return std::nullopt;
    }
    consumeDigits();
    return std::nullopt;
  }

  std::optional<JsonError> scanFractionPart() {
    if (pos_ >= input_.size() || input_[pos_] != '.') {
      return std::nullopt;
    }
    ++pos_;
    if (pos_ >= input_.size() || !IsDigit(input_[pos_])) {
      return makeError(JsonError::Code::InvalidNumber, "Expected digit after decimal point");
    }
    consumeDigits();
    return std::nullopt;
  }

  std::optional<JsonError> scanExponentPart() {
    if (pos_ >= input_.size() || (input_[pos_] != 'e' && input_[pos_] != 'E')) {
      return std::nullopt;
    }
    ++pos_;
    if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
      ++pos_;
    }
    if (pos_ >= input_.size() || !IsDigit(input_[pos_])) {
      return makeError(JsonError::Code::InvalidNumber, "Expected digit in number exponent");
    }
    consumeDigits();
    return std::nullopt;
  }

  static std::int64_t ParseSaturatingExponent(std::string_view token, std::size_t expPos) {
    if (expPos == std::string_view::npos) {
      return 0;
    }
    std::size_t i = expPos + 1;
    const bool negative = (i < token.size() && token[i] == '-');
    if (i < token.size() && (token[i] == '+' || token[i] == '-')) {
      ++i;
    }
    constexpr std::int64_t kMaxAbsExp = 1000000;
    std::int64_t magnitude = 0;
    for (; i < token.size() && IsDigit(token[i]); ++i) {
      if (magnitude < kMaxAbsExp) {
        magnitude = magnitude * 10 + (token[i] - '0');
      }
    }
    return negative ? -magnitude : magnitude;
  }

  static std::optional<std::int64_t> ComputeMantissaScale(std::string_view mantissa) {
    bool seenDot = false;
    bool seenNonZero = false;
    std::int64_t intDigits = 0;
    std::int64_t fracLeadingZeros = 0;
    for (char ch : mantissa) {
      if (ch == '.') {
        seenDot = true;
      } else if (!seenDot && (ch != '0' || intDigits > 0)) {
        ++intDigits;
        seenNonZero = true;
      } else if (seenDot && !seenNonZero) {
        if (ch == '0') {
          ++fracLeadingZeros;
        } else {
          seenNonZero = true;
        }
      }
    }
    if (!seenNonZero) {
      return std::nullopt;
    }
    return (intDigits > 0) ? (intDigits - 1) : -(fracLeadingZeros + 1);
  }

  static bool IsUnderflowToken(std::string_view token) {
    const std::size_t start = (!token.empty() && token.front() == '-') ? 1u : 0u;
    const std::size_t expPos = token.find_first_of("eE", start);
    const std::string_view mantissa = (expPos == std::string_view::npos)
                                          ? token.substr(start)
                                          : token.substr(start, expPos - start);
    const std::optional<std::int64_t> mantissaScale = ComputeMantissaScale(mantissa);
    if (!mantissaScale.has_value()) {
      return true;
    }
    return *mantissaScale + ParseSaturatingExponent(token, expPos) <= -300;
  }

  std::optional<JsonError> parseNumber(double& out) {
    const std::size_t start = pos_;
    if (std::optional<JsonError> error = scanIntegerPart()) {
      return error;
    }
    if (std::optional<JsonError> error = scanFractionPart()) {
      return error;
    }
    if (std::optional<JsonError> error = scanExponentPart()) {
      return error;
    }
    const std::string_view token = input_.substr(start, pos_ - start);
    double parsed = 0.0;
    const std::from_chars_result result =
        std::from_chars(token.data(), token.data() + token.size(), parsed);
    if (result.ptr != token.data() + token.size()) {
      pos_ = start;
      return makeError(JsonError::Code::InvalidNumber, "JSON number is malformed");
    }
    if (result.ec == std::errc::result_out_of_range) {
      // SPEC: RFC 8259 section 6 permits IEEE-754 underflow to 0 while rejecting overflow.
      if (IsUnderflowToken(token)) {
        out = token.front() == '-' ? -0.0 : 0.0;
        return std::nullopt;
      }
      pos_ = start;
      return makeError(JsonError::Code::InvalidNumber, "JSON number is out of finite range");
    }
    if (result.ec != std::errc{} || !std::isfinite(parsed)) {
      pos_ = start;
      return makeError(JsonError::Code::InvalidNumber, "JSON number is out of finite range");
    }
    out = parsed;
    return std::nullopt;
  }

  std::string_view input_;
  const JsonLimits& limits_;
  std::size_t pos_ = 0;
  std::size_t nodesParsed_ = 0;
  std::size_t totalStringBytes_ = 0;
  std::vector<Frame> frames_;
  std::optional<JsonValue> root_;
};

}  // namespace

JsonResult ParseJson(std::string_view input, const JsonLimits& limits) {
  IterativeJsonParser parser(input, limits);
  return parser.parse();
}

}  // namespace donner::lottie
