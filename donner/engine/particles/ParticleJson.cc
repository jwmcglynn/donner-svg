#include "donner/engine/particles/ParticleJson.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace donner::engine {

namespace {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

struct JsonValue {
  std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data = nullptr;

  bool isNull() const { return std::holds_alternative<std::nullptr_t>(data); }
  bool isBool() const { return std::holds_alternative<bool>(data); }
  bool isNumber() const { return std::holds_alternative<double>(data); }
  bool isString() const { return std::holds_alternative<std::string>(data); }
  bool isArray() const { return std::holds_alternative<JsonArray>(data); }
  bool isObject() const { return std::holds_alternative<JsonObject>(data); }

  bool asBool() const { return std::get<bool>(data); }
  double asNumber() const { return std::get<double>(data); }
  const std::string& asString() const { return std::get<std::string>(data); }
  const JsonArray& asArray() const { return std::get<JsonArray>(data); }
  const JsonObject& asObject() const { return std::get<JsonObject>(data); }

  const JsonValue* find(std::string_view key) const {
    if (!isObject()) {
      return nullptr;
    }
    for (const auto& [k, v] : asObject()) {
      if (k == key) {
        return &v;
      }
    }
    return nullptr;
  }
};

ParticleError MakeError(ParticleError::Code code, std::string msg, std::size_t offset = 0) {
  return ParticleError{code, std::move(msg), offset};
}

bool ValidateUtf8Sequence(std::string_view input, std::size_t& pos) {
  const auto b0 = static_cast<unsigned char>(input[pos]);
  if (b0 < 0x80u) {
    ++pos;
    return true;
  }
  if ((b0 & 0xE0u) == 0xC0u) {
    if (pos + 1 >= input.size()) {
      return false;
    }
    const auto b1 = static_cast<unsigned char>(input[pos + 1]);
    if ((b1 & 0xC0u) != 0x80u || b0 < 0xC2u) {
      return false;
    }
    pos += 2;
    return true;
  }
  if ((b0 & 0xF0u) == 0xE0u) {
    if (pos + 2 >= input.size()) {
      return false;
    }
    const auto b1 = static_cast<unsigned char>(input[pos + 1]);
    const auto b2 = static_cast<unsigned char>(input[pos + 2]);
    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
      return false;
    }
    if ((b0 == 0xE0u && b1 < 0xA0u) || (b0 == 0xEDu && b1 >= 0xA0u)) {
      return false;
    }
    pos += 3;
    return true;
  }
  if ((b0 & 0xF8u) == 0xF0u) {
    if (pos + 3 >= input.size()) {
      return false;
    }
    const auto b1 = static_cast<unsigned char>(input[pos + 1]);
    const auto b2 = static_cast<unsigned char>(input[pos + 2]);
    const auto b3 = static_cast<unsigned char>(input[pos + 3]);
    if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
      return false;
    }
    if ((b0 == 0xF0u && b1 < 0x90u) || (b0 == 0xF4u && b1 >= 0x90u) || b0 > 0xF4u) {
      return false;
    }
    pos += 4;
    return true;
  }
  return false;
}

void AppendUtf8(std::string& out, std::uint32_t cp) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

class IterativeJsonParser {
public:
  explicit IterativeJsonParser(std::string_view input) : input_(input) {}

  Expected<JsonValue, ParticleError> parse() {
    if (input_.size() > ParticleLimits::kMaxJsonBytes) {
      return Unexpected(MakeError(ParticleError::Code::LimitExceeded, "JSON input exceeds cap", 0));
    }

    skipWhitespace();
    if (pos_ >= input_.size()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidSyntax, "Empty JSON input", pos_));
    }

    // INVARIANT: Explicit frame stack avoids C++ stack overflow on deeply nested untrusted JSON.
    struct Frame {
      bool isObject = false;
      std::string pendingKey;
      JsonValue container;
    };

    std::vector<Frame> stack;
    JsonValue root;
    bool hasRoot = false;

    auto attachValue = [&](JsonValue value) -> Expected<void, ParticleError> {
      if (stack.empty()) {
        root = std::move(value);
        hasRoot = true;
        return {};
      }
      Frame& parent = stack.back();
      if (parent.isObject) {
        auto& obj = std::get<JsonObject>(parent.container.data);
        if (obj.size() >= ParticleLimits::kMaxJsonObjectMembers) {
          return Unexpected(MakeError(ParticleError::Code::LimitExceeded,
                                      "JSON object exceeds member limit", pos_));
        }
        obj.emplace_back(std::move(parent.pendingKey), std::move(value));
      } else {
        auto& arr = std::get<JsonArray>(parent.container.data);
        if (arr.size() >= ParticleLimits::kMaxJsonArrayElements) {
          return Unexpected(MakeError(ParticleError::Code::LimitExceeded,
                                      "JSON array exceeds element limit", pos_));
        }
        arr.push_back(std::move(value));
      }
      return {};
    };

    bool expectValue = true;
    while (true) {
      skipWhitespace();
      if (expectValue) {
        if (pos_ >= input_.size()) {
          return Unexpected(
              MakeError(ParticleError::Code::InvalidSyntax, "Unexpected end of JSON", pos_));
        }
        if (nodeCount_ >= ParticleLimits::kMaxJsonNodes) {
          return Unexpected(
              MakeError(ParticleError::Code::LimitExceeded, "JSON node count exceeds cap", pos_));
        }
        ++nodeCount_;

        const char ch = input_[pos_];
        if (ch == '{' || ch == '[') {
          if (stack.size() >= ParticleLimits::kMaxJsonDepth) {
            return Unexpected(MakeError(ParticleError::Code::LimitExceeded,
                                        "JSON nesting exceeds depth limit", pos_));
          }
          ++pos_;
          Frame frame;
          frame.isObject = (ch == '{');
          frame.container.data = frame.isObject ? decltype(JsonValue::data)(JsonObject{})
                                                : decltype(JsonValue::data)(JsonArray{});
          skipWhitespace();
          const char closeChar = frame.isObject ? '}' : ']';
          if (pos_ < input_.size() && input_[pos_] == closeChar) {
            ++pos_;
            if (auto r = attachValue(std::move(frame.container)); !r) {
              return Unexpected(r.error());
            }
            expectValue = false;
            continue;
          }
          stack.push_back(std::move(frame));
          if (stack.back().isObject) {
            Expected<std::string, ParticleError> key = parseString();
            if (!key) {
              return Unexpected(key.error());
            }
            skipWhitespace();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
              return Unexpected(
                  MakeError(ParticleError::Code::InvalidSyntax, "Expected ':' after key", pos_));
            }
            ++pos_;
            stack.back().pendingKey = std::move(*key);
          }
          expectValue = true;
          continue;
        }

        Expected<JsonValue, ParticleError> primitive = parsePrimitive();
        if (!primitive) {
          return Unexpected(primitive.error());
        }
        if (auto r = attachValue(std::move(*primitive)); !r) {
          return Unexpected(r.error());
        }
        expectValue = false;
        continue;
      }

      if (stack.empty()) {
        break;
      }
      if (pos_ >= input_.size()) {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidSyntax, "Unterminated JSON container", pos_));
      }
      const char ch = input_[pos_];
      const char closeChar = stack.back().isObject ? '}' : ']';
      if (ch == closeChar) {
        ++pos_;
        JsonValue finished = std::move(stack.back().container);
        stack.pop_back();
        if (auto r = attachValue(std::move(finished)); !r) {
          return Unexpected(r.error());
        }
        expectValue = false;
        continue;
      }
      if (ch == ',') {
        ++pos_;
        skipWhitespace();
        if (stack.back().isObject) {
          Expected<std::string, ParticleError> key = parseString();
          if (!key) {
            return Unexpected(key.error());
          }
          skipWhitespace();
          if (pos_ >= input_.size() || input_[pos_] != ':') {
            return Unexpected(
                MakeError(ParticleError::Code::InvalidSyntax, "Expected ':' after key", pos_));
          }
          ++pos_;
          stack.back().pendingKey = std::move(*key);
        }
        expectValue = true;
        continue;
      }
      return Unexpected(
          MakeError(ParticleError::Code::InvalidSyntax, "Expected ',' or closing delimiter", pos_));
    }

    skipWhitespace();
    if (!hasRoot || pos_ != input_.size()) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidSyntax, "Trailing data after JSON value", pos_));
    }
    return root;
  }

private:
  void skipWhitespace() {
    while (pos_ < input_.size()) {
      const char c = input_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  Expected<std::uint16_t, ParticleError> parseHex4() {
    if (pos_ + 4 > input_.size()) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidSyntax, "Truncated \\u escape", pos_));
    }
    std::uint16_t value = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = input_[pos_++];
      value = static_cast<std::uint16_t>(value << 4);
      if (c >= '0' && c <= '9') {
        value = static_cast<std::uint16_t>(value | static_cast<std::uint16_t>(c - '0'));
      } else if (c >= 'a' && c <= 'f') {
        value = static_cast<std::uint16_t>(value | static_cast<std::uint16_t>(10 + c - 'a'));
      } else if (c >= 'A' && c <= 'F') {
        value = static_cast<std::uint16_t>(value | static_cast<std::uint16_t>(10 + c - 'A'));
      } else {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidSyntax, "Invalid hex digit in \\u escape", pos_));
      }
    }
    return value;
  }

  Expected<std::string, ParticleError> parseString() {
    if (pos_ >= input_.size() || input_[pos_] != '"') {
      return Unexpected(MakeError(ParticleError::Code::InvalidSyntax, "Expected '\"'", pos_));
    }
    ++pos_;
    std::string out;
    while (pos_ < input_.size()) {
      const auto ch = static_cast<unsigned char>(input_[pos_]);
      if (ch == '"') {
        ++pos_;
        return out;
      }
      if (ch < 0x20u) {
        return Unexpected(MakeError(ParticleError::Code::InvalidSyntax,
                                    "Unescaped control character in string", pos_));
      }
      if (ch == '\\') {
        ++pos_;
        if (pos_ >= input_.size()) {
          return Unexpected(
              MakeError(ParticleError::Code::InvalidSyntax, "Truncated escape sequence", pos_));
        }
        const char esc = input_[pos_++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            Expected<std::uint16_t, ParticleError> codeUnit = parseHex4();
            if (!codeUnit) {
              return Unexpected(codeUnit.error());
            }
            if (*codeUnit >= 0xD800u && *codeUnit <= 0xDBFFu) {
              if (pos_ + 2 > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                return Unexpected(MakeError(ParticleError::Code::InvalidSyntax,
                                            "Lone high UTF-16 surrogate", pos_));
              }
              pos_ += 2;
              Expected<std::uint16_t, ParticleError> low = parseHex4();
              if (!low) {
                return Unexpected(low.error());
              }
              if (*low < 0xDC00u || *low > 0xDFFFu) {
                return Unexpected(MakeError(ParticleError::Code::InvalidSyntax,
                                            "Invalid low UTF-16 surrogate", pos_));
              }
              const std::uint32_t cp = 0x10000u +
                                       ((static_cast<std::uint32_t>(*codeUnit) - 0xD800u) << 10) +
                                       (static_cast<std::uint32_t>(*low) - 0xDC00u);
              AppendUtf8(out, cp);
            } else if (*codeUnit >= 0xDC00u && *codeUnit <= 0xDFFFu) {
              return Unexpected(
                  MakeError(ParticleError::Code::InvalidSyntax, "Lone low UTF-16 surrogate", pos_));
            } else {
              AppendUtf8(out, *codeUnit);
            }
            break;
          }
          default:
            return Unexpected(
                MakeError(ParticleError::Code::InvalidSyntax, "Unknown JSON escape", pos_));
        }
      } else {
        const std::size_t start = pos_;
        if (!ValidateUtf8Sequence(input_, pos_)) {
          return Unexpected(
              MakeError(ParticleError::Code::InvalidSyntax, "Invalid UTF-8 in string", start));
        }
        out.append(input_.substr(start, pos_ - start));
      }
      if (out.size() > ParticleLimits::kMaxStringBytes) {
        return Unexpected(
            MakeError(ParticleError::Code::LimitExceeded, "JSON string exceeds length cap", pos_));
      }
    }
    return Unexpected(
        MakeError(ParticleError::Code::InvalidSyntax, "Unterminated JSON string", pos_));
  }

  Expected<JsonValue, ParticleError> parseNumber() {
    const std::size_t start = pos_;
    if (input_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= input_.size()) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidSyntax, "Incomplete JSON number", start));
    }
    if (input_[pos_] == '0') {
      ++pos_;
    } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
      while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
        ++pos_;
      }
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidSyntax, "Invalid JSON number", start));
    }
    if (pos_ < input_.size() && input_[pos_] == '.') {
      ++pos_;
      if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidSyntax, "Invalid fraction in JSON number", pos_));
      }
      while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
        ++pos_;
      }
    }
    if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
        ++pos_;
      }
      if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidSyntax, "Invalid exponent in JSON number", pos_));
      }
      while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
        ++pos_;
      }
    }

    const std::string token(input_.substr(start, pos_ - start));
    char* endPtr = nullptr;
    const double value = std::strtod(token.c_str(), &endPtr);
    if (endPtr != token.c_str() + token.size() || !std::isfinite(value)) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Non-finite or out-of-range number", start));
    }
    JsonValue out;
    out.data = value;
    return out;
  }

  Expected<JsonValue, ParticleError> parsePrimitive() {
    const char ch = input_[pos_];
    if (ch == '"') {
      Expected<std::string, ParticleError> str = parseString();
      if (!str) {
        return Unexpected(str.error());
      }
      JsonValue out;
      out.data = std::move(*str);
      return out;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      return parseNumber();
    }
    if (input_.substr(pos_, 4) == "true") {
      pos_ += 4;
      JsonValue out;
      out.data = true;
      return out;
    }
    if (input_.substr(pos_, 5) == "false") {
      pos_ += 5;
      JsonValue out;
      out.data = false;
      return out;
    }
    if (input_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return JsonValue{};
    }
    return Unexpected(MakeError(ParticleError::Code::InvalidSyntax, "Unexpected JSON token", pos_));
  }

  std::string_view input_;
  std::size_t pos_ = 0;
  std::size_t nodeCount_ = 0;
};

Expected<double, ParticleError> ExpectNumber(const JsonValue& v, std::string_view field) {
  if (!v.isNumber()) {
    return Unexpected(
        MakeError(ParticleError::Code::InvalidValue, "Expected number for " + std::string(field)));
  }
  return v.asNumber();
}

Expected<bool, ParticleError> ExpectBool(const JsonValue& v, std::string_view field) {
  if (!v.isBool()) {
    return Unexpected(
        MakeError(ParticleError::Code::InvalidValue, "Expected bool for " + std::string(field)));
  }
  return v.asBool();
}

Expected<std::uint32_t, ParticleError> ExpectUint32(const JsonValue& v, std::string_view field) {
  if (!v.isNumber()) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                "Expected non-negative integer for " + std::string(field)));
  }
  const double d = v.asNumber();
  if (d < 0.0 || d > static_cast<double>(std::numeric_limits<std::uint32_t>::max()) ||
      std::floor(d) != d) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                "Integer out of range for " + std::string(field)));
  }
  return static_cast<std::uint32_t>(d);
}

Expected<std::uint64_t, ParticleError> ExpectUint64(const JsonValue& v, std::string_view field) {
  if (!v.isNumber()) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                "Expected non-negative integer for " + std::string(field)));
  }
  const double d = v.asNumber();
  if (d < 0.0 || d > 9007199254740992.0 || std::floor(d) != d) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                "Integer out of range for " + std::string(field)));
  }
  return static_cast<std::uint64_t>(d);
}

Expected<ParticleColor, ParticleError> ParseColorJson(const JsonValue& v) {
  if (v.isString()) {
    return ParticleColor::FromHex(v.asString());
  }
  if (v.isArray()) {
    const JsonArray& arr = v.asArray();
    if (arr.size() != 3 && arr.size() != 4) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Color array must have 3 or 4 channels"));
    }
    ParticleColor c;
    auto r = ExpectNumber(arr[0], "color.r");
    auto g = ExpectNumber(arr[1], "color.g");
    auto b = ExpectNumber(arr[2], "color.b");
    if (!r || !g || !b) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid color channel"));
    }
    c.r = static_cast<float>(*r);
    c.g = static_cast<float>(*g);
    c.b = static_cast<float>(*b);
    if (arr.size() == 4) {
      auto a = ExpectNumber(arr[3], "color.a");
      if (!a) {
        return Unexpected(a.error());
      }
      c.a = static_cast<float>(*a);
    }
    return c;
  }
  if (v.isObject()) {
    ParticleColor c;
    if (const JsonValue* r = v.find("r")) {
      auto n = ExpectNumber(*r, "r");
      if (!n) {
        return Unexpected(n.error());
      }
      c.r = static_cast<float>(*n);
    }
    if (const JsonValue* g = v.find("g")) {
      auto n = ExpectNumber(*g, "g");
      if (!n) {
        return Unexpected(n.error());
      }
      c.g = static_cast<float>(*n);
    }
    if (const JsonValue* b = v.find("b")) {
      auto n = ExpectNumber(*b, "b");
      if (!n) {
        return Unexpected(n.error());
      }
      c.b = static_cast<float>(*n);
    }
    if (const JsonValue* a = v.find("a")) {
      auto n = ExpectNumber(*a, "a");
      if (!n) {
        return Unexpected(n.error());
      }
      c.a = static_cast<float>(*n);
    }
    return c;
  }
  return Unexpected(
      MakeError(ParticleError::Code::InvalidValue, "Color must be hex string, array, or object"));
}

Expected<AnimationCurve, ParticleError> ParseAnimationCurveJson(const JsonValue& v) {
  if (!v.isArray()) {
    return Unexpected(
        MakeError(ParticleError::Code::InvalidValue, "AnimationCurve must be an array of keys"));
  }
  const JsonArray& arr = v.asArray();
  if (arr.size() > ParticleLimits::kMaxCurveKeys) {
    return Unexpected(
        MakeError(ParticleError::Code::LimitExceeded, "Curve exceeds maximum keyframe count"));
  }
  AnimationCurve curve;
  curve.keys.reserve(arr.size());
  for (const JsonValue& elem : arr) {
    CurveKeyframe key;
    if (elem.isArray() && elem.asArray().size() == 2) {
      auto t = ExpectNumber(elem.asArray()[0], "key.time");
      auto val = ExpectNumber(elem.asArray()[1], "key.value");
      if (!t || !val) {
        return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid curve key pair"));
      }
      key.time = *t;
      key.value = *val;
      key.linear = true;
    } else if (elem.isObject()) {
      const JsonValue* t = elem.find("time");
      const JsonValue* val = elem.find("value");
      if (!t || !val) {
        return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                    "Curve keyframe requires 'time' and 'value'"));
      }
      auto tn = ExpectNumber(*t, "time");
      auto vn = ExpectNumber(*val, "value");
      if (!tn || !vn) {
        return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid curve keyframe"));
      }
      key.time = *tn;
      key.value = *vn;
      bool hasTangent = false;
      if (const JsonValue* inT = elem.find("inTangent")) {
        auto n = ExpectNumber(*inT, "inTangent");
        if (!n) {
          return Unexpected(n.error());
        }
        key.inTangent = *n;
        hasTangent = true;
      }
      if (const JsonValue* outT = elem.find("outTangent")) {
        auto n = ExpectNumber(*outT, "outTangent");
        if (!n) {
          return Unexpected(n.error());
        }
        key.outTangent = *n;
        hasTangent = true;
      }
      key.linear = !hasTangent;
      if (const JsonValue* lin = elem.find("linear")) {
        auto b = ExpectBool(*lin, "linear");
        if (!b.has_value()) {
          return Unexpected(b.error());
        }
        key.linear = *b;
      }
    } else {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid curve key entry"));
    }
    curve.keys.push_back(key);
  }
  if (auto r = curve.validate(); !r) {
    return Unexpected(r.error());
  }
  return curve;
}

Expected<MinMaxCurve, ParticleError> ParseMinMaxCurveJson(const JsonValue& v) {
  if (v.isNumber()) {
    return MinMaxCurve::Constant(v.asNumber());
  }
  if (v.isArray()) {
    const JsonArray& arr = v.asArray();
    if (arr.size() == 2 && arr[0].isNumber() && arr[1].isNumber()) {
      return MinMaxCurve::Between(arr[0].asNumber(), arr[1].asNumber());
    }
    Expected<AnimationCurve, ParticleError> c = ParseAnimationCurveJson(v);
    if (!c) {
      return Unexpected(c.error());
    }
    return MinMaxCurve::FromCurve(std::move(*c));
  }
  if (!v.isObject()) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                "MinMaxCurve must be number, range, curve array, or object"));
  }
  double multiplier = 1.0;
  if (const JsonValue* m = v.find("multiplier")) {
    auto n = ExpectNumber(*m, "multiplier");
    if (!n) {
      return Unexpected(n.error());
    }
    multiplier = *n;
  }
  if (const JsonValue* minC = v.find("minCurve"); minC != nullptr) {
    const JsonValue* maxC = v.find("maxCurve");
    if (!maxC) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "minCurve requires maxCurve"));
    }
    auto cMin = ParseAnimationCurveJson(*minC);
    auto cMax = ParseAnimationCurveJson(*maxC);
    if (!cMin) {
      return Unexpected(cMin.error());
    }
    if (!cMax) {
      return Unexpected(cMax.error());
    }
    return MinMaxCurve::BetweenCurves(std::move(*cMin), std::move(*cMax), multiplier);
  }
  if (const JsonValue* c = v.find("curve")) {
    auto curve = ParseAnimationCurveJson(*c);
    if (!curve) {
      return Unexpected(curve.error());
    }
    return MinMaxCurve::FromCurve(std::move(*curve), multiplier);
  }
  if (const JsonValue* minV = v.find("min"); minV != nullptr) {
    const JsonValue* maxV = v.find("max");
    if (!maxV) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "min requires max"));
    }
    auto nMin = ExpectNumber(*minV, "min");
    auto nMax = ExpectNumber(*maxV, "max");
    if (!nMin) {
      return Unexpected(nMin.error());
    }
    if (!nMax) {
      return Unexpected(nMax.error());
    }
    return MinMaxCurve::Between(*nMin, *nMax);
  }
  if (const JsonValue* val = v.find("constant")) {
    auto n = ExpectNumber(*val, "constant");
    if (!n) {
      return Unexpected(n.error());
    }
    return MinMaxCurve::Constant(*n);
  }
  return Unexpected(
      MakeError(ParticleError::Code::InvalidValue, "Unrecognized MinMaxCurve object fields"));
}

Expected<ColorGradient, ParticleError> ParseColorGradientJson(const JsonValue& v) {
  if (!v.isObject() && !v.isArray()) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                "ColorGradient must be object or stops array"));
  }
  ColorGradient grad;
  const JsonValue* stops = v.isArray() ? &v : v.find("stops");
  if (stops != nullptr) {
    if (!stops->isArray()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "stops must be an array"));
    }
    if (stops->asArray().size() > ParticleLimits::kMaxGradientKeys) {
      return Unexpected(
          MakeError(ParticleError::Code::LimitExceeded, "Gradient stops exceed limit"));
    }
    for (const JsonValue& stop : stops->asArray()) {
      const JsonValue* t = stop.find("time");
      const JsonValue* col = stop.find("color");
      if (!t || !col) {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidValue, "Gradient stop requires time and color"));
      }
      auto tn = ExpectNumber(*t, "stop.time");
      auto c = ParseColorJson(*col);
      if (!tn) {
        return Unexpected(tn.error());
      }
      if (!c) {
        return Unexpected(c.error());
      }
      grad.colorKeys.push_back(ColorKey{*tn, c->r, c->g, c->b});
      grad.alphaKeys.push_back(AlphaKey{*tn, c->a});
    }
    if (auto r = grad.validate(); !r) {
      return Unexpected(r.error());
    }
    return grad;
  }

  if (const JsonValue* cks = v.find("colorKeys")) {
    if (!cks->isArray() || cks->asArray().size() > ParticleLimits::kMaxGradientKeys) {
      return Unexpected(
          MakeError(ParticleError::Code::LimitExceeded, "Invalid or oversized colorKeys"));
    }
    for (const JsonValue& k : cks->asArray()) {
      const JsonValue* t = k.find("time");
      const JsonValue* col = k.find("color");
      if (!t || !col) {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidValue, "colorKey requires time and color"));
      }
      auto tn = ExpectNumber(*t, "colorKey.time");
      auto c = ParseColorJson(*col);
      if (!tn) {
        return Unexpected(tn.error());
      }
      if (!c) {
        return Unexpected(c.error());
      }
      grad.colorKeys.push_back(ColorKey{*tn, c->r, c->g, c->b});
    }
  }
  if (const JsonValue* aks = v.find("alphaKeys")) {
    if (!aks->isArray() || aks->asArray().size() > ParticleLimits::kMaxGradientKeys) {
      return Unexpected(
          MakeError(ParticleError::Code::LimitExceeded, "Invalid or oversized alphaKeys"));
    }
    for (const JsonValue& k : aks->asArray()) {
      const JsonValue* t = k.find("time");
      const JsonValue* a = k.find("alpha");
      if (!t || !a) {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidValue, "alphaKey requires time and alpha"));
      }
      auto tn = ExpectNumber(*t, "alphaKey.time");
      auto an = ExpectNumber(*a, "alphaKey.alpha");
      if (!tn) {
        return Unexpected(tn.error());
      }
      if (!an) {
        return Unexpected(an.error());
      }
      grad.alphaKeys.push_back(AlphaKey{*tn, static_cast<float>(*an)});
    }
  }
  if (auto r = grad.validate(); !r) {
    return Unexpected(r.error());
  }
  return grad;
}

Expected<MinMaxGradient, ParticleError> ParseMinMaxGradientJson(const JsonValue& v) {
  if (v.isString()) {
    auto c = ParticleColor::FromHex(v.asString());
    if (!c) {
      return Unexpected(c.error());
    }
    return MinMaxGradient::Solid(*c);
  }
  if (v.isArray()) {
    if (!v.asArray().empty() && v.asArray()[0].isObject()) {
      auto g = ParseColorGradientJson(v);
      if (!g) {
        return Unexpected(g.error());
      }
      return MinMaxGradient::FromGradient(std::move(*g));
    }
    auto c = ParseColorJson(v);
    if (!c) {
      return Unexpected(c.error());
    }
    return MinMaxGradient::Solid(*c);
  }
  if (!v.isObject()) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid MinMaxGradient value"));
  }
  if (const JsonValue* minG = v.find("minGradient")) {
    const JsonValue* maxG = v.find("maxGradient");
    if (!maxG) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "minGradient requires maxGradient"));
    }
    auto gMin = ParseColorGradientJson(*minG);
    auto gMax = ParseColorGradientJson(*maxG);
    if (!gMin) {
      return Unexpected(gMin.error());
    }
    if (!gMax) {
      return Unexpected(gMax.error());
    }
    return MinMaxGradient::BetweenGradients(std::move(*gMin), std::move(*gMax));
  }
  if (v.find("stops") || v.find("colorKeys") || v.find("alphaKeys")) {
    auto g = ParseColorGradientJson(v);
    if (!g) {
      return Unexpected(g.error());
    }
    return MinMaxGradient::FromGradient(std::move(*g));
  }
  if (const JsonValue* minC = v.find("min")) {
    const JsonValue* maxC = v.find("max");
    if (!maxC) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "min requires max color"));
    }
    auto cMin = ParseColorJson(*minC);
    auto cMax = ParseColorJson(*maxC);
    if (!cMin) {
      return Unexpected(cMin.error());
    }
    if (!cMax) {
      return Unexpected(cMax.error());
    }
    return MinMaxGradient::Between(*cMin, *cMax);
  }
  if (const JsonValue* col = v.find("color")) {
    auto c = ParseColorJson(*col);
    if (!c) {
      return Unexpected(c.error());
    }
    return MinMaxGradient::Solid(*c);
  }
  auto c = ParseColorJson(v);
  if (!c) {
    return Unexpected(c.error());
  }
  return MinMaxGradient::Solid(*c);
}

Expected<ShapeType, ParticleError> ParseShapeType(std::string_view name) {
  if (name == "point") {
    return ShapeType::Point;
  }
  if (name == "circle") {
    return ShapeType::Circle;
  }
  if (name == "circleEdge" || name == "circle_edge" || name == "ring") {
    return ShapeType::CircleEdge;
  }
  if (name == "cone") {
    return ShapeType::Cone;
  }
  if (name == "edge") {
    return ShapeType::Edge;
  }
  if (name == "box") {
    return ShapeType::Box;
  }
  return Unexpected(
      MakeError(ParticleError::Code::InvalidValue, "Unknown shape type: " + std::string(name)));
}

Expected<void, ParticleError> ParseBurstsJson(const JsonValue& v, std::vector<Burst>& out) {
  if (!v.isArray()) {
    return Unexpected(MakeError(ParticleError::Code::InvalidValue, "bursts must be an array"));
  }
  if (v.asArray().size() > ParticleLimits::kMaxBurstsPerEmitter) {
    return Unexpected(MakeError(ParticleError::Code::LimitExceeded, "Too many bursts"));
  }
  out.clear();
  out.reserve(v.asArray().size());
  for (const JsonValue& item : v.asArray()) {
    if (!item.isObject()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Burst must be an object"));
    }
    Burst burst;
    if (const JsonValue* t = item.find("time")) {
      auto n = ExpectNumber(*t, "burst.time");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.time = *n;
    }
    if (const JsonValue* count = item.find("count")) {
      auto n = ExpectUint32(*count, "burst.count");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.minCount = *n;
      burst.maxCount = *n;
    }
    if (const JsonValue* minC = item.find("minCount")) {
      auto n = ExpectUint32(*minC, "burst.minCount");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.minCount = *n;
    }
    if (const JsonValue* maxC = item.find("maxCount")) {
      auto n = ExpectUint32(*maxC, "burst.maxCount");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.maxCount = *n;
    }
    if (const JsonValue* cyc = item.find("cycles")) {
      auto n = ExpectUint32(*cyc, "burst.cycles");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.cycles = *n;
    }
    if (const JsonValue* interval = item.find("interval")) {
      auto n = ExpectNumber(*interval, "burst.interval");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.interval = *n;
    }
    if (const JsonValue* prob = item.find("probability")) {
      auto n = ExpectNumber(*prob, "burst.probability");
      if (!n) {
        return Unexpected(n.error());
      }
      burst.probability = *n;
    }
    out.push_back(burst);
  }
  return {};
}

Expected<void, ParticleError> ParseShapeJson(const JsonValue& v, ShapeModule& shape) {
  if (v.isString()) {
    auto st = ParseShapeType(v.asString());
    if (!st) {
      return Unexpected(st.error());
    }
    shape.type = *st;
    return {};
  }
  if (!v.isObject()) {
    return Unexpected(
        MakeError(ParticleError::Code::InvalidValue, "shape must be string or object"));
  }
  if (const JsonValue* en = v.find("enabled")) {
    auto b = ExpectBool(*en, "shape.enabled");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    shape.enabled = *b;
  }
  if (const JsonValue* type = v.find("type")) {
    if (!type->isString()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "shape.type must be string"));
    }
    auto st = ParseShapeType(type->asString());
    if (!st) {
      return Unexpected(st.error());
    }
    shape.type = *st;
  }
  if (const JsonValue* rad = v.find("radius")) {
    auto n = ExpectNumber(*rad, "shape.radius");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.radius = *n;
  }
  if (const JsonValue* ang = v.find("angle")) {
    auto n = ExpectNumber(*ang, "shape.angle");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.angleDegrees = *n;
  }
  if (const JsonValue* arc = v.find("arc")) {
    auto n = ExpectNumber(*arc, "shape.arc");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.arcDegrees = *n;
  }
  if (const JsonValue* len = v.find("length")) {
    auto n = ExpectNumber(*len, "shape.length");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.length = *n;
  }
  if (const JsonValue* box = v.find("box")) {
    if (!box->isArray() || box->asArray().size() != 2) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "shape.box must be [w, h]"));
    }
    auto w = ExpectNumber(box->asArray()[0], "shape.box.x");
    auto h = ExpectNumber(box->asArray()[1], "shape.box.y");
    if (!w || !h) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid shape.box values"));
    }
    shape.boxSize = Vector2d(*w, *h);
  }
  if (const JsonValue* randDir = v.find("randomDirection")) {
    auto n = ExpectNumber(*randDir, "shape.randomDirection");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.randomDirectionAmount = *n;
  }
  if (const JsonValue* align = v.find("alignToDirection")) {
    auto b = ExpectBool(*align, "shape.alignToDirection");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    shape.alignToDirection = *b;
  }
  return {};
}

Expected<void, ParticleError> ParseVelocityAndLimitModules(const JsonValue& obj,
                                                           EmitterDescription& out) {
  if (const JsonValue* vel = obj.find("velocityOverLifetime")) {
    if (!vel->isObject()) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "velocityOverLifetime must be an object"));
    }
    out.velocityOverLifetime.enabled = true;
    if (const JsonValue* en = vel->find("enabled")) {
      auto b = ExpectBool(*en, "velocityOverLifetime.enabled");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.velocityOverLifetime.enabled = *b;
    }
    if (const JsonValue* sp = vel->find("space"); sp && sp->isString()) {
      out.velocityOverLifetime.space =
          sp->asString() == "world" ? SimulationSpace::World : SimulationSpace::Local;
    }
    if (const JsonValue* x = vel->find("x")) {
      auto c = ParseMinMaxCurveJson(*x);
      if (!c) {
        return Unexpected(c.error());
      }
      out.velocityOverLifetime.x = std::move(*c);
    }
    if (const JsonValue* y = vel->find("y")) {
      auto c = ParseMinMaxCurveJson(*y);
      if (!c) {
        return Unexpected(c.error());
      }
      out.velocityOverLifetime.y = std::move(*c);
    }
    if (const JsonValue* r = vel->find("radial")) {
      auto c = ParseMinMaxCurveJson(*r);
      if (!c) {
        return Unexpected(c.error());
      }
      out.velocityOverLifetime.radial = std::move(*c);
    }
  }

  if (const JsonValue* lim = obj.find("limitVelocityOverLifetime")) {
    if (!lim->isObject()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                  "limitVelocityOverLifetime must be an object"));
    }
    out.limitVelocityOverLifetime.enabled = true;
    if (const JsonValue* en = lim->find("enabled")) {
      auto b = ExpectBool(*en, "limitVelocityOverLifetime.enabled");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.limitVelocityOverLifetime.enabled = *b;
    }
    if (const JsonValue* l = lim->find("limit")) {
      auto c = ParseMinMaxCurveJson(*l);
      if (!c) {
        return Unexpected(c.error());
      }
      out.limitVelocityOverLifetime.limit = std::move(*c);
    }
    if (const JsonValue* d = lim->find("dampen")) {
      auto n = ExpectNumber(*d, "limitVelocityOverLifetime.dampen");
      if (!n) {
        return Unexpected(n.error());
      }
      out.limitVelocityOverLifetime.dampen = *n;
    }
  }
  return {};
}

Expected<void, ParticleError> ParseLifetimeStyleModules(const JsonValue& obj,
                                                        EmitterDescription& out) {
  if (const JsonValue* sz = obj.find("sizeOverLifetime")) {
    if (sz->isObject() && sz->find("curve")) {
      out.sizeOverLifetime.enabled = true;
      if (const JsonValue* en = sz->find("enabled")) {
        auto b = ExpectBool(*en, "sizeOverLifetime.enabled");
        if (!b.has_value()) {
          return Unexpected(b.error());
        }
        out.sizeOverLifetime.enabled = *b;
      }
      auto c = ParseMinMaxCurveJson(*sz);
      if (!c) {
        return Unexpected(c.error());
      }
      out.sizeOverLifetime.curve = std::move(*c);
    } else {
      auto c = ParseMinMaxCurveJson(*sz);
      if (!c) {
        return Unexpected(c.error());
      }
      out.sizeOverLifetime.enabled = true;
      out.sizeOverLifetime.curve = std::move(*c);
    }
  }

  if (const JsonValue* rot = obj.find("rotationOverLifetime")) {
    if (rot->isObject() && rot->find("angularVelocity")) {
      out.rotationOverLifetime.enabled = true;
      if (const JsonValue* en = rot->find("enabled")) {
        auto b = ExpectBool(*en, "rotationOverLifetime.enabled");
        if (!b.has_value()) {
          return Unexpected(b.error());
        }
        out.rotationOverLifetime.enabled = *b;
      }
      auto c = ParseMinMaxCurveJson(*rot->find("angularVelocity"));
      if (!c) {
        return Unexpected(c.error());
      }
      out.rotationOverLifetime.angularVelocity = std::move(*c);
    } else {
      auto c = ParseMinMaxCurveJson(*rot);
      if (!c) {
        return Unexpected(c.error());
      }
      out.rotationOverLifetime.enabled = true;
      out.rotationOverLifetime.angularVelocity = std::move(*c);
    }
  }

  if (const JsonValue* col = obj.find("colorOverLifetime")) {
    if (col->isObject() && col->find("gradient")) {
      out.colorOverLifetime.enabled = true;
      if (const JsonValue* en = col->find("enabled")) {
        auto b = ExpectBool(*en, "colorOverLifetime.enabled");
        if (!b.has_value()) {
          return Unexpected(b.error());
        }
        out.colorOverLifetime.enabled = *b;
      }
      auto g = ParseMinMaxGradientJson(*col->find("gradient"));
      if (!g) {
        return Unexpected(g.error());
      }
      out.colorOverLifetime.gradient = std::move(*g);
    } else {
      auto g = ParseMinMaxGradientJson(*col);
      if (!g) {
        return Unexpected(g.error());
      }
      out.colorOverLifetime.enabled = true;
      out.colorOverLifetime.gradient = std::move(*g);
    }
  }
  return {};
}

Expected<void, ParticleError> ParseNoiseAndSheetModules(const JsonValue& obj,
                                                        EmitterDescription& out) {
  if (const JsonValue* noise = obj.find("noise")) {
    if (!noise->isObject()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "noise must be an object"));
    }
    out.noise.enabled = true;
    if (const JsonValue* en = noise->find("enabled")) {
      auto b = ExpectBool(*en, "noise.enabled");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.noise.enabled = *b;
    }
    if (const JsonValue* str = noise->find("strength")) {
      auto c = ParseMinMaxCurveJson(*str);
      if (!c) {
        return Unexpected(c.error());
      }
      out.noise.strength = std::move(*c);
    }
    if (const JsonValue* freq = noise->find("frequency")) {
      auto n = ExpectNumber(*freq, "noise.frequency");
      if (!n) {
        return Unexpected(n.error());
      }
      out.noise.frequency = *n;
    }
    if (const JsonValue* scroll = noise->find("scrollSpeed")) {
      auto n = ExpectNumber(*scroll, "noise.scrollSpeed");
      if (!n) {
        return Unexpected(n.error());
      }
      out.noise.scrollSpeed = *n;
    }
    if (const JsonValue* oct = noise->find("octaves")) {
      auto n = ExpectUint32(*oct, "noise.octaves");
      if (!n) {
        return Unexpected(n.error());
      }
      out.noise.octaves = *n;
    }
    if (const JsonValue* pa = noise->find("positionAmount")) {
      auto n = ExpectNumber(*pa, "noise.positionAmount");
      if (!n) {
        return Unexpected(n.error());
      }
      out.noise.positionAmount = *n;
    }
    if (const JsonValue* ra = noise->find("rotationAmount")) {
      auto n = ExpectNumber(*ra, "noise.rotationAmount");
      if (!n) {
        return Unexpected(n.error());
      }
      out.noise.rotationAmount = *n;
    }
    if (const JsonValue* sa = noise->find("sizeAmount")) {
      auto n = ExpectNumber(*sa, "noise.sizeAmount");
      if (!n) {
        return Unexpected(n.error());
      }
      out.noise.sizeAmount = *n;
    }
  }

  if (const JsonValue* sheet = obj.find("textureSheet")) {
    if (!sheet->isObject()) {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "textureSheet must be an object"));
    }
    out.textureSheet.enabled = true;
    if (const JsonValue* en = sheet->find("enabled")) {
      auto b = ExpectBool(*en, "textureSheet.enabled");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.textureSheet.enabled = *b;
    }
    if (const JsonValue* tx = sheet->find("tilesX")) {
      auto n = ExpectUint32(*tx, "textureSheet.tilesX");
      if (!n) {
        return Unexpected(n.error());
      }
      out.textureSheet.tilesX = *n;
    }
    if (const JsonValue* ty = sheet->find("tilesY")) {
      auto n = ExpectUint32(*ty, "textureSheet.tilesY");
      if (!n) {
        return Unexpected(n.error());
      }
      out.textureSheet.tilesY = *n;
    }
    if (const JsonValue* f = sheet->find("frameOverTime")) {
      auto c = ParseMinMaxCurveJson(*f);
      if (!c) {
        return Unexpected(c.error());
      }
      out.textureSheet.frameOverTime = std::move(*c);
    }
    if (const JsonValue* sf = sheet->find("startFrame")) {
      auto c = ParseMinMaxCurveJson(*sf);
      if (!c) {
        return Unexpected(c.error());
      }
      out.textureSheet.startFrame = std::move(*c);
    }
    if (const JsonValue* cyc = sheet->find("cycles")) {
      auto n = ExpectNumber(*cyc, "textureSheet.cycles");
      if (!n) {
        return Unexpected(n.error());
      }
      out.textureSheet.cycles = *n;
    }
  }
  return {};
}

Expected<void, ParticleError> ParseTrailsAndSubEmitters(const JsonValue& obj,
                                                        EmitterDescription& out) {
  if (const JsonValue* trails = obj.find("trails")) {
    if (!trails->isObject()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "trails must be an object"));
    }
    out.trails.enabled = true;
    if (const JsonValue* en = trails->find("enabled")) {
      auto b = ExpectBool(*en, "trails.enabled");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.trails.enabled = *b;
    }
    if (const JsonValue* ratio = trails->find("ratio")) {
      auto n = ExpectNumber(*ratio, "trails.ratio");
      if (!n) {
        return Unexpected(n.error());
      }
      out.trails.ratio = *n;
    }
    if (const JsonValue* life = trails->find("lifetime")) {
      auto c = ParseMinMaxCurveJson(*life);
      if (!c) {
        return Unexpected(c.error());
      }
      out.trails.lifetime = std::move(*c);
    }
    if (const JsonValue* dist = trails->find("minVertexDistance")) {
      auto n = ExpectNumber(*dist, "trails.minVertexDistance");
      if (!n) {
        return Unexpected(n.error());
      }
      out.trails.minVertexDistance = *n;
    }
    if (const JsonValue* width = trails->find("widthOverTrail")) {
      auto c = ParseMinMaxCurveJson(*width);
      if (!c) {
        return Unexpected(c.error());
      }
      out.trails.widthOverTrail = std::move(*c);
    }
    if (const JsonValue* colLife = trails->find("colorOverLifetime")) {
      auto g = ParseMinMaxGradientJson(*colLife);
      if (!g) {
        return Unexpected(g.error());
      }
      out.trails.colorOverLifetime = std::move(*g);
    }
    if (const JsonValue* colTrail = trails->find("colorOverTrail")) {
      auto g = ParseMinMaxGradientJson(*colTrail);
      if (!g) {
        return Unexpected(g.error());
      }
      out.trails.colorOverTrail = std::move(*g);
    }
    if (const JsonValue* inherit = trails->find("inheritParticleColor")) {
      auto b = ExpectBool(*inherit, "trails.inheritParticleColor");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.trails.inheritParticleColor = *b;
    }
    if (const JsonValue* die = trails->find("dieWithParticles")) {
      auto b = ExpectBool(*die, "trails.dieWithParticles");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.trails.dieWithParticles = *b;
    }
    if (const JsonValue* maxPts = trails->find("maxPointsPerParticle")) {
      auto n = ExpectUint32(*maxPts, "trails.maxPointsPerParticle");
      if (!n) {
        return Unexpected(n.error());
      }
      out.trails.maxPointsPerParticle = *n;
    }
  }

  if (const JsonValue* subs = obj.find("subEmitters")) {
    if (!subs->isArray() || subs->asArray().size() > ParticleLimits::kMaxSubEmittersPerEmitter) {
      return Unexpected(
          MakeError(ParticleError::Code::LimitExceeded, "Invalid or oversized subEmitters array"));
    }
    for (const JsonValue& item : subs->asArray()) {
      if (!item.isObject()) {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidValue, "Sub-emitter entry must be an object"));
      }
      SubEmitterEntry entry;
      if (const JsonValue* trig = item.find("trigger")) {
        if (!trig->isString()) {
          return Unexpected(
              MakeError(ParticleError::Code::InvalidValue, "subEmitter.trigger must be a string"));
        }
        if (trig->asString() == "birth") {
          entry.trigger = SubEmitterTrigger::Birth;
        } else if (trig->asString() == "death") {
          entry.trigger = SubEmitterTrigger::Death;
        } else if (trig->asString() == "manual") {
          entry.trigger = SubEmitterTrigger::Manual;
        } else {
          return Unexpected(MakeError(ParticleError::Code::InvalidValue,
                                      "Unknown sub-emitter trigger: " + trig->asString()));
        }
      }
      if (const JsonValue* name = item.find("emitter"); name && name->isString()) {
        entry.emitterName = name->asString();
      }
      if (const JsonValue* idx = item.find("emitterIndex")) {
        auto n = ExpectUint32(*idx, "subEmitter.emitterIndex");
        if (!n) {
          return Unexpected(n.error());
        }
        entry.emitterIndex = *n;
      }
      if (const JsonValue* prob = item.find("probability")) {
        auto n = ExpectNumber(*prob, "subEmitter.probability");
        if (!n) {
          return Unexpected(n.error());
        }
        entry.emitProbability = *n;
      }
      if (const JsonValue* cnt = item.find("count")) {
        auto n = ExpectUint32(*cnt, "subEmitter.count");
        if (!n) {
          return Unexpected(n.error());
        }
        entry.emitCount = *n;
      }
      if (const JsonValue* ic = item.find("inheritColor")) {
        auto b = ExpectBool(*ic, "subEmitter.inheritColor");
        if (!b.has_value()) {
          return Unexpected(b.error());
        }
        entry.inheritColor = *b;
      }
      if (const JsonValue* isz = item.find("inheritSize")) {
        auto b = ExpectBool(*isz, "subEmitter.inheritSize");
        if (!b.has_value()) {
          return Unexpected(b.error());
        }
        entry.inheritSize = *b;
      }
      out.subEmitters.push_back(std::move(entry));
    }
  }
  return {};
}

Expected<void, ParticleError> ParseVisualAndRenderFields(const JsonValue& obj,
                                                         EmitterDescription& out) {
  if (const JsonValue* blend = obj.find("blendMode")) {
    if (!blend->isString()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "blendMode must be string"));
    }
    if (blend->asString() == "additive") {
      out.blendMode = BlendMode::Additive;
    } else if (blend->asString() == "normal" || blend->asString() == "alpha") {
      out.blendMode = BlendMode::Normal;
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Unknown blendMode: " + blend->asString()));
    }
  }
  if (const JsonValue* rm = obj.find("renderMode")) {
    if (!rm->isString()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "renderMode must be string"));
    }
    if (rm->asString() == "stretchedBillboard" || rm->asString() == "stretched") {
      out.renderMode = RenderMode::StretchedBillboard;
    } else if (rm->asString() == "billboard") {
      out.renderMode = RenderMode::Billboard;
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Unknown renderMode: " + rm->asString()));
    }
  }
  if (const JsonValue* vs = obj.find("velocityScale")) {
    auto n = ExpectNumber(*vs, "velocityScale");
    if (!n) {
      return Unexpected(n.error());
    }
    out.velocityScale = *n;
  }
  if (const JsonValue* ls = obj.find("lengthScale")) {
    auto n = ExpectNumber(*ls, "lengthScale");
    if (!n) {
      return Unexpected(n.error());
    }
    out.lengthScale = *n;
  }
  if (const JsonValue* sort = obj.find("sortMode"); sort && sort->isString()) {
    if (sort->asString() == "oldestFirst") {
      out.sortMode = SortMode::OldestFirst;
    } else if (sort->asString() == "youngestFirst") {
      out.sortMode = SortMode::YoungestFirst;
    } else if (sort->asString() == "none") {
      out.sortMode = SortMode::None;
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Unknown sortMode: " + sort->asString()));
    }
  }

  if (const JsonValue* vis = obj.find("visual")) {
    if (vis->isString()) {
      const std::string& s = vis->asString();
      if (!s.empty() && s[0] == '#') {
        out.visual.kind = VisualKind::SvgElementRef;
        out.visual.svgHref = s;
      } else if (s == "circle") {
        out.visual.kind = VisualKind::BuiltinShape;
        out.visual.builtinShape = BuiltinShapeKind::Circle;
      } else if (s == "square" || s == "rect") {
        out.visual.kind = VisualKind::BuiltinShape;
        out.visual.builtinShape = BuiltinShapeKind::Square;
      } else if (s == "diamond") {
        out.visual.kind = VisualKind::BuiltinShape;
        out.visual.builtinShape = BuiltinShapeKind::Diamond;
      } else if (s == "star") {
        out.visual.kind = VisualKind::BuiltinShape;
        out.visual.builtinShape = BuiltinShapeKind::Star;
      } else {
        return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Unknown visual: " + s));
      }
    } else if (vis->isObject()) {
      if (const JsonValue* href = vis->find("href"); href && href->isString()) {
        out.visual.kind = VisualKind::SvgElementRef;
        out.visual.svgHref = href->asString();
      } else if (const JsonValue* path = vis->find("path"); path && path->isString()) {
        out.visual.kind = VisualKind::SvgPath;
        out.visual.svgPathData = path->asString();
      } else if (const JsonValue* sprite = vis->find("sprite"); sprite && sprite->isString()) {
        out.visual.kind = VisualKind::Sprite;
        out.visual.spritePath = sprite->asString();
      } else if (const JsonValue* shape = vis->find("shape"); shape && shape->isString()) {
        out.visual.kind = VisualKind::BuiltinShape;
        if (shape->asString() == "square" || shape->asString() == "rect") {
          out.visual.builtinShape = BuiltinShapeKind::Square;
        } else if (shape->asString() == "diamond") {
          out.visual.builtinShape = BuiltinShapeKind::Diamond;
        } else if (shape->asString() == "star") {
          out.visual.builtinShape = BuiltinShapeKind::Star;
        } else {
          out.visual.builtinShape = BuiltinShapeKind::Circle;
        }
      }
      if (const JsonValue* rad = vis->find("baseRadius")) {
        auto n = ExpectNumber(*rad, "visual.baseRadius");
        if (!n) {
          return Unexpected(n.error());
        }
        out.visual.baseRadius = *n;
      }
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "visual must be string or object"));
    }
  }
  return {};
}

Expected<EmitterDescription, ParticleError> ParseEmitterObject(const JsonValue& obj) {
  if (!obj.isObject()) {
    return Unexpected(
        MakeError(ParticleError::Code::InvalidValue, "Emitter definition must be a JSON object"));
  }
  EmitterDescription out;
  if (const JsonValue* name = obj.find("name")) {
    if (!name->isString()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "name must be a string"));
    }
    out.name = name->asString();
  }
  if (const JsonValue* dur = obj.find("duration")) {
    auto n = ExpectNumber(*dur, "duration");
    if (!n) {
      return Unexpected(n.error());
    }
    out.duration = *n;
  }
  if (const JsonValue* loop = obj.find("loop")) {
    auto b = ExpectBool(*loop, "loop");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    out.loop = *b;
  }
  if (const JsonValue* prewarm = obj.find("prewarm")) {
    auto b = ExpectBool(*prewarm, "prewarm");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    out.prewarm = *b;
  }
  if (const JsonValue* poa = obj.find("playOnAwake")) {
    auto b = ExpectBool(*poa, "playOnAwake");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    out.playOnAwake = *b;
  }
  if (const JsonValue* ss = obj.find("simulationSpeed")) {
    auto n = ExpectNumber(*ss, "simulationSpeed");
    if (!n) {
      return Unexpected(n.error());
    }
    out.simulationSpeed = *n;
  }
  if (const JsonValue* delay = obj.find("delay") ? obj.find("delay") : obj.find("startDelay")) {
    auto c = ParseMinMaxCurveJson(*delay);
    if (!c) {
      return Unexpected(c.error());
    }
    out.startDelay = std::move(*c);
  }
  if (const JsonValue* life = obj.find("startLifetime")) {
    auto c = ParseMinMaxCurveJson(*life);
    if (!c) {
      return Unexpected(c.error());
    }
    out.startLifetime = std::move(*c);
  }
  if (const JsonValue* spd = obj.find("startSpeed")) {
    auto c = ParseMinMaxCurveJson(*spd);
    if (!c) {
      return Unexpected(c.error());
    }
    out.startSpeed = std::move(*c);
  }
  if (const JsonValue* sz = obj.find("startSize")) {
    auto c = ParseMinMaxCurveJson(*sz);
    if (!c) {
      return Unexpected(c.error());
    }
    out.startSize = std::move(*c);
  }
  if (const JsonValue* rot = obj.find("startRotation")) {
    auto c = ParseMinMaxCurveJson(*rot);
    if (!c) {
      return Unexpected(c.error());
    }
    out.startRotation = std::move(*c);
  }
  if (const JsonValue* col = obj.find("startColor")) {
    auto g = ParseMinMaxGradientJson(*col);
    if (!g) {
      return Unexpected(g.error());
    }
    out.startColor = std::move(*g);
  }
  if (const JsonValue* grav = obj.find("gravity")) {
    if (grav->isNumber()) {
      out.gravity = Vector2d(0.0, grav->asNumber());
    } else if (grav->isArray() && grav->asArray().size() == 2) {
      auto gx = ExpectNumber(grav->asArray()[0], "gravity.x");
      auto gy = ExpectNumber(grav->asArray()[1], "gravity.y");
      if (!gx || !gy) {
        return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid gravity vector"));
      }
      out.gravity = Vector2d(*gx, *gy);
    } else if (grav->isObject()) {
      auto gx = grav->find("x") ? ExpectNumber(*grav->find("x"), "gravity.x")
                                : Expected<double, ParticleError>(0.0);
      auto gy = grav->find("y") ? ExpectNumber(*grav->find("y"), "gravity.y")
                                : Expected<double, ParticleError>(0.0);
      if (!gx || !gy) {
        return Unexpected(MakeError(ParticleError::Code::InvalidValue, "Invalid gravity object"));
      }
      out.gravity = Vector2d(*gx, *gy);
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "gravity must be number, [x,y], or {x,y}"));
    }
  }
  if (const JsonValue* gm = obj.find("gravityModifier")) {
    auto c = ParseMinMaxCurveJson(*gm);
    if (!c) {
      return Unexpected(c.error());
    }
    out.gravityModifier = std::move(*c);
  }
  if (const JsonValue* sp = obj.find("space")) {
    if (!sp->isString()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "space must be string"));
    }
    if (sp->asString() == "local") {
      out.space = SimulationSpace::Local;
    } else if (sp->asString() == "world") {
      out.space = SimulationSpace::World;
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Unknown space: " + sp->asString()));
    }
  }
  if (const JsonValue* sm = obj.find("scalingMode"); sm && sm->isString()) {
    if (sm->asString() == "local") {
      out.scalingMode = ScalingMode::Local;
    } else if (sm->asString() == "shape") {
      out.scalingMode = ScalingMode::Shape;
    } else if (sm->asString() == "hierarchy") {
      out.scalingMode = ScalingMode::Hierarchy;
    } else {
      return Unexpected(
          MakeError(ParticleError::Code::InvalidValue, "Unknown scalingMode: " + sm->asString()));
    }
  }
  if (const JsonValue* mp = obj.find("maxParticles")) {
    auto n = ExpectUint32(*mp, "maxParticles");
    if (!n) {
      return Unexpected(n.error());
    }
    out.maxParticles = *n;
  }
  if (const JsonValue* seed = obj.find("seed")) {
    auto n = ExpectUint64(*seed, "seed");
    if (!n) {
      return Unexpected(n.error());
    }
    out.seed = *n;
  }
  if (const JsonValue* rate = obj.find("rate") ? obj.find("rate") : obj.find("rateOverTime")) {
    auto c = ParseMinMaxCurveJson(*rate);
    if (!c) {
      return Unexpected(c.error());
    }
    out.emission.rateOverTime = std::move(*c);
  }
  if (const JsonValue* rDist = obj.find("rateOverDistance")) {
    auto c = ParseMinMaxCurveJson(*rDist);
    if (!c) {
      return Unexpected(c.error());
    }
    out.emission.rateOverDistance = std::move(*c);
  }
  if (const JsonValue* bursts = obj.find("bursts")) {
    if (auto r = ParseBurstsJson(*bursts, out.emission.bursts); !r) {
      return Unexpected(r.error());
    }
  }
  if (const JsonValue* emission = obj.find("emission"); emission && emission->isObject()) {
    if (const JsonValue* en = emission->find("enabled")) {
      auto b = ExpectBool(*en, "emission.enabled");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      out.emission.enabled = *b;
    }
    if (const JsonValue* r = emission->find("rateOverTime") ? emission->find("rateOverTime")
                                                            : emission->find("rate")) {
      auto c = ParseMinMaxCurveJson(*r);
      if (!c) {
        return Unexpected(c.error());
      }
      out.emission.rateOverTime = std::move(*c);
    }
    if (const JsonValue* rd = emission->find("rateOverDistance")) {
      auto c = ParseMinMaxCurveJson(*rd);
      if (!c) {
        return Unexpected(c.error());
      }
      out.emission.rateOverDistance = std::move(*c);
    }
    if (const JsonValue* bs = emission->find("bursts")) {
      if (auto r = ParseBurstsJson(*bs, out.emission.bursts); !r) {
        return Unexpected(r.error());
      }
    }
  }
  if (const JsonValue* shape = obj.find("shape")) {
    if (auto r = ParseShapeJson(*shape, out.shape); !r) {
      return Unexpected(r.error());
    }
  }
  if (auto r = ParseVelocityAndLimitModules(obj, out); !r) {
    return Unexpected(r.error());
  }
  if (auto r = ParseLifetimeStyleModules(obj, out); !r) {
    return Unexpected(r.error());
  }
  if (auto r = ParseNoiseAndSheetModules(obj, out); !r) {
    return Unexpected(r.error());
  }
  if (auto r = ParseTrailsAndSubEmitters(obj, out); !r) {
    return Unexpected(r.error());
  }
  if (auto r = ParseVisualAndRenderFields(obj, out); !r) {
    return Unexpected(r.error());
  }
  if (auto r = out.validate(); !r) {
    return Unexpected(r.error());
  }
  return out;
}

}  // namespace

Expected<EmitterDescription, ParticleError> ParseEmitterJson(std::string_view json) {
  IterativeJsonParser parser(json);
  Expected<JsonValue, ParticleError> parsed = parser.parse();
  if (!parsed) {
    return Unexpected(parsed.error());
  }
  return ParseEmitterObject(*parsed);
}

Expected<ParticleEffectDescription, ParticleError> ParseParticleEffectJson(std::string_view json) {
  IterativeJsonParser parser(json);
  Expected<JsonValue, ParticleError> parsed = parser.parse();
  if (!parsed) {
    return Unexpected(parsed.error());
  }
  if (!parsed->isObject()) {
    return Unexpected(
        MakeError(ParticleError::Code::InvalidValue, "Effect root must be a JSON object"));
  }

  ParticleEffectDescription effect;
  if (const JsonValue* emitters = parsed->find("emitters")) {
    if (!emitters->isArray()) {
      return Unexpected(MakeError(ParticleError::Code::InvalidValue, "emitters must be an array"));
    }
    if (emitters->asArray().size() > ParticleLimits::kMaxEmittersPerEffect) {
      return Unexpected(
          MakeError(ParticleError::Code::LimitExceeded, "emitters exceeds maximum count"));
    }
    for (const JsonValue& entry : emitters->asArray()) {
      Expected<EmitterDescription, ParticleError> emitter = ParseEmitterObject(entry);
      if (!emitter) {
        return Unexpected(emitter.error());
      }
      effect.emitters.push_back(std::move(*emitter));
    }
    if (const JsonValue* subs = parsed->find("subEmitters")) {
      if (!subs->isArray()) {
        return Unexpected(
            MakeError(ParticleError::Code::InvalidValue, "subEmitters must be an array"));
      }
      if (effect.emitters.size() + subs->asArray().size() > ParticleLimits::kMaxEmittersPerEffect) {
        return Unexpected(
            MakeError(ParticleError::Code::LimitExceeded, "Total emitters exceed maximum count"));
      }
      for (const JsonValue& entry : subs->asArray()) {
        Expected<EmitterDescription, ParticleError> sub = ParseEmitterObject(entry);
        if (!sub) {
          return Unexpected(sub.error());
        }
        effect.subEmitters.push_back(std::move(*sub));
      }
    }
  } else {
    Expected<EmitterDescription, ParticleError> single = ParseEmitterObject(*parsed);
    if (!single) {
      return Unexpected(single.error());
    }
    effect.emitters.push_back(std::move(*single));
  }

  if (auto r = effect.validate(); !r) {
    return Unexpected(r.error());
  }
  return effect;
}

}  // namespace donner::engine
