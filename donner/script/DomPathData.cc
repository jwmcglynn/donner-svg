#include "donner/script/DomPathData.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/script/DomObjects.h"
#include "donner/script/DomSequence.h"
#include "donner/svg/SVGPathElement.h"

namespace donner::script {

namespace {

using Step = SequenceReader::Step;

/// A segment that a script gave, after the conversion to its types. It can be invalid.
struct SegmentArgument {
  char type = 0;                   ///< The command, or zero if the type is not one ASCII character.
  std::array<double, 7> values{};  ///< As many values as an arc has.
  std::size_t valueCount = 0;      ///< Number of values, which can be larger than the array.
};

std::optional<svg::SVGPathElement> ThisPath(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGPathElement> path =
      element ? element->tryCast<svg::SVGPathElement>() : std::nullopt;
  if (element && !path) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return path;
}

/// Get `normalize` of the settings. Returns nothing after an exception.
std::optional<svg::SVGPathDataOptions> ReadSettings(JSContext* context, JSValueConst settings) {
  if (JS_IsUndefined(settings) || JS_IsNull(settings)) {
    return svg::SVGPathDataOptions{};
  }
  if (!JS_IsObject(settings)) {
    JS_ThrowTypeError(context, "The settings are not an object");
    return std::nullopt;
  }
  const JSValue normalize = JS_GetPropertyStr(context, settings, "normalize");
  if (JS_IsException(normalize)) {
    return std::nullopt;
  }
  const svg::SVGPathDataOptions options{.normalize = JS_ToBool(context, normalize) != 0};
  JS_FreeValue(context, normalize);
  return options;
}

JSValue MakeValues(JSContext* context, std::span<const double> values) {
  const JSValue array = JS_NewArray(context);
  for (std::size_t i = 0; i < values.size() && !JS_IsException(array); ++i) {
    if (JS_DefinePropertyValueUint32(context, array, static_cast<std::uint32_t>(i),
                                     JS_NewFloat64(context, values[i]), JS_PROP_C_W_E) < 0) {
      JS_FreeValue(context, array);
      return JS_EXCEPTION;
    }
  }
  return array;
}

/// Define a property. Takes ownership of \p value, which can be an exception.
bool DefineProperty(JSContext* context, JSValueConst object, const char* name, JSValue value) {
  return !JS_IsException(value) &&
         JS_DefinePropertyValueStr(context, object, name, value, JS_PROP_C_W_E) >= 0;
}

JSValue MakeSegment(JSContext* context, const svg::SVGPathSegment& segment) {
  const JSValue object = JS_NewObject(context);
  if (JS_IsException(object) ||
      (DefineProperty(context, object, "type", JS_NewStringLen(context, &segment.type, 1)) &&
       DefineProperty(context, object, "values", MakeValues(context, segment.values)))) {
    return object;
  }
  JS_FreeValue(context, object);
  return JS_EXCEPTION;
}

/// Get the type of a segment. Returns false after an exception.
bool ReadType(JSContext* context, JSValueConst object, SegmentArgument& segment) {
  const JSValue type = JS_GetPropertyStr(context, object, "type");
  if (JS_IsException(type)) {
    return false;
  }
  if (JS_IsUndefined(type)) {
    JS_ThrowTypeError(context, "The segment has no type");
    return false;
  }
  std::size_t length = 0;
  const char* const text = JS_ToCStringLen(context, &length, type);
  JS_FreeValue(context, type);
  if (text == nullptr) {
    return false;
  }
  segment.type = length == 1 ? text[0] : '\0';
  JS_FreeCString(context, text);
  return true;
}

/// Get the values of a segment. Returns false after an exception.
bool ReadValues(JSContext* context, JSValueConst object, SegmentArgument& segment) {
  const JSValue values = JS_GetPropertyStr(context, object, "values");
  SequenceReader reader(context);
  Step step = Step::Failed;
  if (!JS_IsException(values) && reader.start(values)) {
    step = reader.next();
  }
  while (step == Step::Value) {
    double value = 0.0;
    if (JS_ToFloat64(context, &value, reader.value()) != 0) {
      step = Step::Failed;
      break;
    }
    if (segment.valueCount < segment.values.size()) {
      segment.values[segment.valueCount] = value;
    }
    ++segment.valueCount;
    step = reader.next();
  }
  JS_FreeValue(context, values);
  return step == Step::Done;
}

std::optional<SegmentArgument> ReadSegment(JSContext* context, JSValueConst object) {
  if (!JS_IsObject(object)) {
    JS_ThrowTypeError(context, "The segment is not an object");
    return std::nullopt;
  }
  // SPEC: Web IDL, conversion to a dictionary: read and convert the members in the order of their
  // names. Both are required.
  SegmentArgument segment;
  if (!ReadType(context, object, segment) || !ReadValues(context, object, segment)) {
    return std::nullopt;
  }
  return segment;
}

/// Number of values that a command needs, or nothing if there is no such command.
std::optional<std::size_t> ValueCountOf(char type) {
  constexpr std::array<std::string_view, 8> kTypesByCount = {"Zz",   "HhVv", "MmLlTt", "",
                                                             "QqSs", "",     "Cc",     "Aa"};
  for (std::size_t count = 0; count < kTypesByCount.size(); ++count) {
    if (kTypesByCount[count].find(type) != std::string_view::npos) {
      return count;
    }
  }
  return std::nullopt;
}

/// Whether the value at \p index is one of the two flags of an arc.
bool IsArcFlag(char type, std::size_t index) {
  return (type == 'A' || type == 'a') && (index == 3 || index == 4);
}

/// Whether a segment can be a part of a path, where \p isFirst tells whether it is the first one.
/// Rounds the flags of an arc.
bool CheckSegment(SegmentArgument& segment, bool isFirst) {
  if (ValueCountOf(segment.type) != segment.valueCount ||
      (isFirst && segment.type != 'M' && segment.type != 'm')) {
    return false;
  }
  for (std::size_t i = 0; i < segment.valueCount; ++i) {
    double& value = segment.values[i];
    if (!(std::abs(value) <= std::numeric_limits<float>::max())) {
      return false;
    }
    if (IsArcFlag(segment.type, i)) {
      // SPEC: The values have the type `float`, so a number that is almost 0 or 1 is a flag.
      value = static_cast<float>(value);
      if (value != 0.0 && value != 1.0) {
        return false;
      }
    }
  }
  return true;
}

/// Add a segment to path data. Returns false after an exception.
bool AppendSegment(DomCall& call, const SegmentArgument& segment, std::string& data) {
  const std::size_t oldSize = data.size();
  data += data.empty() ? "" : " ";
  data += segment.type == 'z' ? 'Z' : segment.type;
  for (const double value : std::span(segment.values).first(segment.valueCount)) {
    const JSValue number = JS_NewFloat64(call.context(), value);
    std::size_t length = 0;
    const char* const text = JS_ToCStringLen(call.context(), &length, number);
    JS_FreeValue(call.context(), number);
    if (text == nullptr) {
      return false;
    }
    data += ' ';
    data.append(text, length);
    JS_FreeCString(call.context(), text);
  }
  return call.reserveCopy(data.size() - oldSize);
}

/**
 * Convert an argument to path data.
 *
 * @param call The call.
 * @param sequence The argument.
 * @return The valid segments before the first invalid one, or nothing after an exception.
 */
std::optional<std::string> ReadPathData(DomCall& call, JSValueConst sequence) {
  SequenceReader reader(call.context());
  if (!reader.start(sequence)) {
    return std::nullopt;
  }
  std::string data;
  bool isValid = true;
  Step step = reader.next();
  while (step == Step::Value) {
    std::optional<SegmentArgument> segment = ReadSegment(call.context(), reader.value());
    if (!segment) {
      return std::nullopt;
    }
    // INVARIANT: Convert the segments after an invalid one too. Their errors still count, and
    // nothing is written then.
    isValid = isValid && CheckSegment(*segment, data.empty());
    if (isValid && !AppendSegment(call, *segment, data)) {
      return std::nullopt;
    }
    step = reader.next();
  }
  return step == Step::Done ? std::make_optional(std::move(data)) : std::nullopt;
}

}  // namespace

JSValue GetPathData(DomCall& call) {
  constexpr std::size_t kSegmentsPerCheck = 256;
  JSContext* const context = call.context();
  const std::optional<svg::SVGPathElement> path = ThisPath(call);
  const std::optional<svg::SVGPathDataOptions> options =
      path ? ReadSettings(context, call.argument(0)) : std::nullopt;
  if (!options) {
    return JS_EXCEPTION;
  }
  const std::vector<svg::SVGPathSegment> segments = path->getPathData(*options);
  const JSValue array = JS_NewArray(context);
  for (std::size_t i = 0; i < segments.size() && !JS_IsException(array); ++i) {
    if (i % kSegmentsPerCheck == 0 && !call.objects().engine().checkLimits()) {
      JS_FreeValue(context, array);
      return DomCall::limitReached();
    }
    const JSValue segment = MakeSegment(context, segments[i]);
    if (JS_IsException(segment) ||
        JS_DefinePropertyValueUint32(context, array, static_cast<std::uint32_t>(i), segment,
                                     JS_PROP_C_W_E) < 0) {
      JS_FreeValue(context, array);
      return JS_EXCEPTION;
    }
  }
  return array;
}

JSValue SetPathData(DomCall& call) {
  std::optional<svg::SVGPathElement> path = ThisPath(call);
  const std::optional<std::string> data =
      path ? ReadPathData(call, call.argument(0)) : std::nullopt;
  if (!data) {
    return JS_EXCEPTION;
  }
  if (!data->empty()) {
    return call.writeAttribute(*path, "d", *data);
  }
  path->removeAttribute("d");
  return JS_UNDEFINED;
}

}  // namespace donner::script
