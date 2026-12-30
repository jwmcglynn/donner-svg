#include "donner/base/json/JsonSerializer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace donner::json {
namespace {

void AppendEscapedString(std::string_view text, std::string& out) {
  static constexpr char kHex[] = "0123456789abcdef";
  out.push_back('"');
  for (char raw : text) {
    const unsigned char ch = static_cast<unsigned char>(raw);
    switch (ch) {
      case '"': out.append("\\\""); break;
      case '\\': out.append("\\\\"); break;
      case '\b': out.append("\\b"); break;
      case '\f': out.append("\\f"); break;
      case '\n': out.append("\\n"); break;
      case '\r': out.append("\\r"); break;
      case '\t': out.append("\\t"); break;
      default:
        if (ch < 0x20u) {
          out.append("\\u00");
          out.push_back(kHex[(ch >> 4u) & 0xFu]);
          out.push_back(kHex[ch & 0xFu]);
        } else {
          out.push_back(raw);
        }
        break;
    }
  }
  out.push_back('"');
}

void AppendFloat(double value, std::string& out) {
  if (!std::isfinite(value)) {
    out.append("null");
    return;
  }
  std::string formatted = std::format("{}", value);
  if (formatted.find_first_of(".eE") == std::string::npos) {
    formatted.append(".0");
  }
  out.append(formatted);
}

void AppendIndent(std::size_t depth, int indent, std::string& out) {
  if (indent > 0 && depth > 0) {
    out.append(depth * static_cast<std::size_t>(indent), ' ');
  }
}

struct WriteFrame {
  const JsonValue* container = nullptr;
  std::vector<std::size_t> objectOrder;
  std::size_t nextIndex = 0;
  bool isObject = false;
};

WriteFrame MakeWriteFrame(const JsonValue& container, bool sortObjectKeys) {
  WriteFrame frame;
  frame.container = &container;
  frame.isObject = container.isObject();
  if (frame.isObject) {
    const JsonValue::Object& obj = *container.asObject();
    frame.objectOrder.resize(obj.size());
    for (std::size_t i = 0; i < obj.size(); ++i) {
      frame.objectOrder[i] = i;
    }
    if (sortObjectKeys) {
      std::sort(frame.objectOrder.begin(), frame.objectOrder.end(),
                [&obj](std::size_t a, std::size_t b) { return obj[a].key < obj[b].key; });
    }
  }
  return frame;
}

void AppendScalar(const JsonValue& value, std::string& out) {
  switch (value.type()) {
    case JsonValue::Type::Null: out.append("null"); break;
    case JsonValue::Type::Bool: out.append(*value.asBool() ? "true" : "false"); break;
    case JsonValue::Type::Integer: out.append(std::format("{}", *value.asInteger())); break;
    case JsonValue::Type::Unsigned: out.append(std::format("{}", *value.asUnsigned())); break;
    case JsonValue::Type::Float: AppendFloat(*value.asFloat(), out); break;
    case JsonValue::Type::String: AppendEscapedString(*value.asString(), out); break;
    case JsonValue::Type::Array:
    case JsonValue::Type::Object: break;
  }
}

void BeginValue(const JsonValue& value, const JsonSerializeOptions& options,
                std::vector<WriteFrame>& stack, std::string& out) {
  if (value.isArray()) {
    const JsonValue::Array& arr = *value.asArray();
    if (arr.empty()) {
      out.append("[]");
      return;
    }
    out.push_back('[');
    stack.push_back(MakeWriteFrame(value, options.sortObjectKeys));
    return;
  }
  if (value.isObject()) {
    const JsonValue::Object& obj = *value.asObject();
    if (obj.empty()) {
      out.append("{}");
      return;
    }
    out.push_back('{');
    stack.push_back(MakeWriteFrame(value, options.sortObjectKeys));
    return;
  }
  AppendScalar(value, out);
}

void CloseContainer(const WriteFrame& frame, std::size_t remainingDepth, int indent,
                    std::string& out) {
  if (indent >= 0) {
    out.push_back('\n');
    AppendIndent(remainingDepth, indent, out);
  }
  out.push_back(frame.isObject ? '}' : ']');
}

constexpr int kMaxIndent = 32;

}  // namespace

std::string SerializeJson(const JsonValue& value, const JsonSerializeOptions& options) {
  const int indent = options.indent >= 0 ? std::min(options.indent, kMaxIndent) : -1;
  std::string out;
  std::vector<WriteFrame> stack;
  BeginValue(value, options, stack, out);
  while (!stack.empty()) {
    WriteFrame& frame = stack.back();
    const std::size_t count =
        frame.isObject ? frame.objectOrder.size() : frame.container->asArray()->size();
    if (frame.nextIndex >= count) {
      const WriteFrame finished = std::move(frame);
      stack.pop_back();
      CloseContainer(finished, stack.size(), indent, out);
      continue;
    }
    if (frame.nextIndex > 0) {
      out.push_back(',');
    }
    if (indent >= 0) {
      out.push_back('\n');
      AppendIndent(stack.size(), indent, out);
    }
    const std::size_t idx = frame.nextIndex++;
    if (frame.isObject) {
      const JsonValue::Member& member = (*frame.container->asObject())[frame.objectOrder[idx]];
      AppendEscapedString(member.key, out);
      out.append(indent >= 0 ? ": " : ":");
      BeginValue(member.value, options, stack, out);
    } else {
      BeginValue((*frame.container->asArray())[idx], options, stack, out);
    }
  }
  return out;
}

}  // namespace donner::json
