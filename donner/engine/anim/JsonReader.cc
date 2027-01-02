#include "donner/engine/anim/JsonReader.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace donner::engine {
namespace {

bool IsJsonWhitespace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
}

bool IsHexDigit(char c, std::uint32_t& digit) {
  if (c >= '0' && c <= '9') {
    digit = static_cast<std::uint32_t>(c - '0');
    return true;
  }
  if (c >= 'a' && c <= 'f') {
    digit = static_cast<std::uint32_t>(10 + (c - 'a'));
    return true;
  }
  if (c >= 'A' && c <= 'F') {
    digit = static_cast<std::uint32_t>(10 + (c - 'A'));
    return true;
  }
  return false;
}

void AppendUtf8Codepoint(std::uint32_t cp, std::string& out) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

bool MapSimpleEscape(char esc, char& mapped) {
  constexpr std::string_view kEscChars = "\"\\/bfnrt";
  constexpr std::string_view kMappedChars = "\"\\/\b\f\n\r\t";
  const std::size_t idx = kEscChars.find(esc);
  if (idx == std::string_view::npos) {
    return false;
  }
  mapped = kMappedChars[idx];
  return true;
}

class JsonParserImpl {
public:
  JsonParserImpl(std::string_view input, const AnimLimits& limits)
      : input_(input), limits_(limits) {}

  Expected<AnimJsonValue, AnimError> parse();

private:
  struct ContainerFrame {
    bool isObject = false;
    bool expectKey = false;
    bool expectCommaOrEnd = false;
    std::string pendingKey;
    AnimJsonValue container;
  };

  void skipWhitespace() {
    while (pos_ < input_.size() && IsJsonWhitespace(input_[pos_])) {
      ++pos_;
    }
  }

  bool consumeDigits() {
    const std::size_t before = pos_;
    while (pos_ < input_.size() && IsAsciiDigit(input_[pos_])) {
      ++pos_;
    }
    return pos_ > before;
  }

  Expected<void, AnimError> countNode() {
    if (++nodeCount_ > limits_.maxJsonNodes) {
      return Unexpected(
          AnimError{AnimErrorCode::LimitExceeded, "JSON node count exceeds limit", pos_});
    }
    return {};
  }

  Expected<std::uint32_t, AnimError> parseHex4();
  Expected<void, AnimError> parseEscape(std::string& out);
  Expected<std::string, AnimError> parseString();
  Expected<void, AnimError> scanNumberInteger(std::size_t start);
  Expected<void, AnimError> scanNumberFractionAndExponent();
  Expected<double, AnimError> parseNumber();
  Expected<AnimJsonValue, AnimError> parseLiteralOrNumber();
  Expected<AnimJsonValue, AnimError> parseScalarOrOpenContainer(std::vector<ContainerFrame>& stack,
                                                                bool& openedContainer);
  Expected<bool, AnimError> attachValue(std::vector<ContainerFrame>& stack, AnimJsonValue value,
                                        AnimJsonValue& rootOut);
  Expected<void, AnimError> stepContainerSeparator(std::vector<ContainerFrame>& stack,
                                                   bool& closedContainer);
  Expected<void, AnimError> readObjectKey(ContainerFrame& frame);

  std::string_view input_;
  const AnimLimits& limits_;
  std::size_t pos_ = 0;
  std::size_t nodeCount_ = 0;
};

Expected<std::uint32_t, AnimError> JsonParserImpl::parseHex4() {
  if (pos_ + 4u > input_.size()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Truncated \\u escape in JSON string", pos_});
  }
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    std::uint32_t digit = 0;
    if (!IsHexDigit(input_[pos_ + static_cast<std::size_t>(i)], digit)) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidSyntax, "Invalid hex digit in \\u escape", pos_});
    }
    value = (value << 4u) | digit;
  }
  pos_ += 4u;
  return value;
}

Expected<void, AnimError> JsonParserImpl::parseEscape(std::string& out) {
  if (pos_ >= input_.size()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Unterminated escape in JSON string", pos_});
  }
  const char esc = input_[pos_++];
  char mapped = 0;
  if (MapSimpleEscape(esc, mapped)) {
    out.push_back(mapped);
    return {};
  }
  if (esc != 'u') {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Unknown escape sequence in JSON string", pos_});
  }
  auto unit = parseHex4();
  if (!unit.has_value()) {
    return Unexpected(unit.error());
  }
  if (*unit >= 0xD800u && *unit <= 0xDFFFu) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Surrogate escapes are unsupported", pos_});
  }
  AppendUtf8Codepoint(*unit, out);
  return {};
}

Expected<std::string, AnimError> JsonParserImpl::parseString() {
  if (pos_ >= input_.size() || input_[pos_] != '"') {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Expected '\"' to start JSON string", pos_});
  }
  ++pos_;
  std::string out;
  while (pos_ < input_.size()) {
    const unsigned char ch = static_cast<unsigned char>(input_[pos_++]);
    if (ch == '"') {
      return out;
    }
    if (ch < 0x20u) {
      return Unexpected(AnimError{AnimErrorCode::InvalidSyntax,
                                  "Unescaped control character in JSON string", pos_ - 1u});
    }
    if (ch == '\\') {
      auto err = parseEscape(out);
      if (!err.has_value()) {
        return Unexpected(err.error());
      }
    } else {
      out.push_back(static_cast<char>(ch));
    }
    if (out.size() > limits_.maxStringBytes) {
      return Unexpected(
          AnimError{AnimErrorCode::LimitExceeded, "JSON string exceeds byte limit", pos_});
    }
  }
  return Unexpected(AnimError{AnimErrorCode::InvalidSyntax, "Unterminated JSON string", pos_});
}

Expected<void, AnimError> JsonParserImpl::scanNumberInteger(std::size_t start) {
  if (pos_ < input_.size() && input_[pos_] == '-') {
    ++pos_;
  }
  if (pos_ >= input_.size() || !IsAsciiDigit(input_[pos_])) {
    return Unexpected(AnimError{AnimErrorCode::InvalidSyntax, "Invalid JSON number", start});
  }
  if (input_[pos_] == '0') {
    ++pos_;
  } else {
    consumeDigits();
  }
  return {};
}

Expected<void, AnimError> JsonParserImpl::scanNumberFractionAndExponent() {
  if (pos_ < input_.size() && input_[pos_] == '.') {
    ++pos_;
    if (!consumeDigits()) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidSyntax, "Invalid fractional part in JSON number", pos_});
    }
  }
  if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
    ++pos_;
    if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
      ++pos_;
    }
    if (!consumeDigits()) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidSyntax, "Invalid exponent in JSON number", pos_});
    }
  }
  return {};
}

Expected<double, AnimError> JsonParserImpl::parseNumber() {
  const std::size_t start = pos_;
  if (auto err = scanNumberInteger(start); !err.has_value()) {
    return Unexpected(err.error());
  }
  if (auto err = scanNumberFractionAndExponent(); !err.has_value()) {
    return Unexpected(err.error());
  }
  double value = 0.0;
  const char* begin = input_.data() + start;
  const char* end = input_.data() + pos_;
  const auto res = std::from_chars(begin, end, value);
  if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(value)) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Non-finite or unparseable JSON number", start});
  }
  return value;
}

Expected<AnimJsonValue, AnimError> JsonParserImpl::parseLiteralOrNumber() {
  const char ch = input_[pos_];
  if (ch == 't' && input_.substr(pos_, 4u) == "true") {
    pos_ += 4u;
    return AnimJsonValue(true);
  }
  if (ch == 'f' && input_.substr(pos_, 5u) == "false") {
    pos_ += 5u;
    return AnimJsonValue(false);
  }
  if (ch == 'n' && input_.substr(pos_, 4u) == "null") {
    pos_ += 4u;
    return AnimJsonValue{};
  }
  if (ch == '-' || IsAsciiDigit(ch)) {
    auto num = parseNumber();
    if (!num.has_value()) {
      return Unexpected(num.error());
    }
    return AnimJsonValue(*num);
  }
  return Unexpected(AnimError{AnimErrorCode::InvalidSyntax, "Unexpected token in JSON", pos_});
}

Expected<AnimJsonValue, AnimError> JsonParserImpl::parseScalarOrOpenContainer(
    std::vector<ContainerFrame>& stack, bool& openedContainer) {
  openedContainer = false;
  skipWhitespace();
  if (pos_ >= input_.size()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Unexpected end of JSON input", pos_});
  }
  if (auto cnt = countNode(); !cnt.has_value()) {
    return Unexpected(cnt.error());
  }

  const char ch = input_[pos_];
  if (ch == '{' || ch == '[') {
    if (stack.size() >= limits_.maxJsonDepth) {
      return Unexpected(
          AnimError{AnimErrorCode::LimitExceeded, "JSON nesting exceeds max depth", pos_});
    }
    ++pos_;
    const bool isObj = (ch == '{');
    ContainerFrame frame;
    frame.isObject = isObj;
    frame.expectKey = isObj;
    frame.container =
        isObj ? AnimJsonValue(AnimJsonValue::Object{}) : AnimJsonValue(AnimJsonValue::Array{});
    stack.push_back(std::move(frame));
    openedContainer = true;
    return AnimJsonValue{};
  }
  if (ch == '"') {
    auto str = parseString();
    if (!str.has_value()) {
      return Unexpected(str.error());
    }
    return AnimJsonValue(std::move(*str));
  }
  return parseLiteralOrNumber();
}

Expected<bool, AnimError> JsonParserImpl::attachValue(std::vector<ContainerFrame>& stack,
                                                      AnimJsonValue value, AnimJsonValue& rootOut) {
  if (stack.empty()) {
    rootOut = std::move(value);
    return true;
  }
  ContainerFrame& parent = stack.back();
  if (parent.isObject) {
    parent.container.asObject()->push_back(
        AnimJsonValue::Member{std::move(parent.pendingKey), std::move(value)});
  } else {
    parent.container.asArray()->push_back(std::move(value));
  }
  parent.expectCommaOrEnd = true;
  parent.expectKey = false;
  return false;
}

Expected<void, AnimError> JsonParserImpl::readObjectKey(ContainerFrame& frame) {
  auto key = parseString();
  if (!key.has_value()) {
    return Unexpected(key.error());
  }
  skipWhitespace();
  if (pos_ >= input_.size() || input_[pos_] != ':') {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Expected ':' after JSON object key", pos_});
  }
  ++pos_;
  frame.pendingKey = std::move(*key);
  frame.expectKey = false;
  return {};
}

Expected<void, AnimError> JsonParserImpl::stepContainerSeparator(std::vector<ContainerFrame>& stack,
                                                                 bool& closedContainer) {
  closedContainer = false;
  skipWhitespace();
  if (pos_ >= input_.size()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidSyntax, "Unterminated JSON container", pos_});
  }
  ContainerFrame& frame = stack.back();
  const char closeChar = frame.isObject ? '}' : ']';
  if (input_[pos_] == closeChar) {
    ++pos_;
    closedContainer = true;
    return {};
  }
  if (frame.expectCommaOrEnd) {
    if (input_[pos_] != ',') {
      return Unexpected(AnimError{AnimErrorCode::InvalidSyntax,
                                  "Expected ',' or closing delimiter in JSON", pos_});
    }
    ++pos_;
    skipWhitespace();
    frame.expectCommaOrEnd = false;
    frame.expectKey = frame.isObject;
  }
  if (frame.isObject && frame.expectKey) {
    return readObjectKey(frame);
  }
  return {};
}

Expected<AnimJsonValue, AnimError> JsonParserImpl::parse() {
  if (input_.size() > limits_.maxInputBytes) {
    return Unexpected(
        AnimError{AnimErrorCode::InputTooLarge, "JSON input exceeds maxInputBytes", 0});
  }

  std::vector<ContainerFrame> stack;
  AnimJsonValue root;
  bool haveRoot = false;

  while (!haveRoot) {
    if (!stack.empty()) {
      bool closed = false;
      auto sep = stepContainerSeparator(stack, closed);
      if (!sep.has_value()) {
        return Unexpected(sep.error());
      }
      if (closed) {
        AnimJsonValue completed = std::move(stack.back().container);
        stack.pop_back();
        auto done = attachValue(stack, std::move(completed), root);
        if (!done.has_value()) {
          return Unexpected(done.error());
        }
        haveRoot = *done;
        continue;
      }
    }

    bool opened = false;
    auto val = parseScalarOrOpenContainer(stack, opened);
    if (!val.has_value()) {
      return Unexpected(val.error());
    }
    if (!opened) {
      auto done = attachValue(stack, std::move(*val), root);
      if (!done.has_value()) {
        return Unexpected(done.error());
      }
      haveRoot = *done;
    }
  }

  skipWhitespace();
  if (pos_ != input_.size()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidSyntax, "Trailing characters after JSON value", pos_});
  }
  return root;
}

}  // namespace

const AnimJsonValue* AnimJsonValue::find(std::string_view key) const UTILS_LIFETIME_BOUND {
  const Object* object = asObject();
  if (object == nullptr) {
    return nullptr;
  }
  for (auto it = object->rbegin(); it != object->rend(); ++it) {
    if (it->key == key) {
      return &it->value;
    }
  }
  return nullptr;
}

Expected<AnimJsonValue, AnimError> ParseAnimJson(std::string_view input, const AnimLimits& limits) {
  JsonParserImpl parser(input, limits);
  return parser.parse();
}

}  // namespace donner::engine
