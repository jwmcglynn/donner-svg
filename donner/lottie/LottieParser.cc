#include "donner/lottie/LottieParser.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/encoding/Base64.h"
#include "donner/base/encoding/JpegDecoder.h"
#include "donner/base/encoding/PngDecoder.h"
#include "donner/lottie/JsonParser.h"

namespace donner::lottie {
namespace {

constexpr std::size_t kMaxDashesPerStroke = 64u;
constexpr double kMinDimension = 1e-6;

std::string_view BytesToStringView(std::span<const std::uint8_t> bytes) {
  if (bytes.empty()) {
    return {};
  }
  return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

struct ParseContext {
  const LottieLimits& limits;
  std::size_t totalLayers = 0;
  std::size_t totalShapes = 0;
  std::size_t totalVertices = 0;
  std::size_t totalImageBytes = 0;
  std::size_t retainedBytes = 0;
  std::optional<LottieError> error;

  void addBytes(std::size_t bytes) {
    if (bytes <= std::numeric_limits<std::size_t>::max() - retainedBytes) {
      retainedBytes += bytes;
    }
  }
};

std::optional<double> ReadFiniteNumber(const JsonValue* value) {
  const double* num = value != nullptr ? value->asNumber() : nullptr;
  return (num != nullptr && std::isfinite(*num)) ? std::optional(*num) : std::nullopt;
}

double ReadFiniteNumberOr(const JsonValue* value, double fallback) {
  return ReadFiniteNumber(value).value_or(fallback);
}

std::optional<int> ReadCheckedInt(const JsonValue* value) {
  const std::optional<double> num = ReadFiniteNumber(value);
  if (!num.has_value()) {
    return std::nullopt;
  }
  constexpr double kMinInt = static_cast<double>(std::numeric_limits<int>::min());
  constexpr double kMaxInt = static_cast<double>(std::numeric_limits<int>::max());
  if (*num < kMinInt || *num > kMaxInt) {
    return std::nullopt;
  }
  return static_cast<int>(*num);
}

int ReadCheckedIntOr(const JsonValue* value, int fallback) {
  return ReadCheckedInt(value).value_or(fallback);
}

std::string ReadStringOr(const JsonValue* value, std::string_view fallback = {}) {
  const std::string* str = value != nullptr ? value->asString() : nullptr;
  return str != nullptr ? *str : std::string(fallback);
}

bool ReadBoolOr(const JsonValue* value, bool fallback = false) {
  if (value == nullptr) {
    return fallback;
  }
  if (const bool* b = value->asBool()) {
    return *b;
  }
  if (const double* num = value->asNumber()) {
    return *num != 0.0;
  }
  return fallback;
}

std::optional<int> ParseHexDigit(char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return ch - 'a' + 10;
  }
  if (ch >= 'A' && ch <= 'F') {
    return ch - 'A' + 10;
  }
  return std::nullopt;
}

std::optional<double> ParseHexByte(std::string_view hex, std::size_t offset) {
  const std::optional<int> hi = ParseHexDigit(hex[offset]);
  const std::optional<int> lo = ParseHexDigit(hex[offset + 1]);
  if (!hi.has_value() || !lo.has_value()) {
    return std::nullopt;
  }
  return static_cast<double>((*hi << 4) | *lo) / 255.0;
}

std::optional<Color4d> ParseHexColor3(std::string_view hex) {
  const auto r = ParseHexDigit(hex[0]);
  const auto g = ParseHexDigit(hex[1]);
  const auto b = ParseHexDigit(hex[2]);
  if (!r || !g || !b) {
    return std::nullopt;
  }
  return Color4d{(*r * 17) / 255.0, (*g * 17) / 255.0, (*b * 17) / 255.0, 1.0};
}

std::optional<Color4d> ParseHexColor(std::string_view hex) {
  if (!hex.empty() && hex.front() == '#') {
    hex.remove_prefix(1);
  }
  if (hex.size() == 3) {
    return ParseHexColor3(hex);
  }
  if (hex.size() != 6 && hex.size() != 8) {
    return std::nullopt;
  }
  const auto r = ParseHexByte(hex, 0);
  const auto g = ParseHexByte(hex, 2);
  const auto b = ParseHexByte(hex, 4);
  const auto a = (hex.size() == 8) ? ParseHexByte(hex, 6) : std::optional<double>(1.0);
  if (!r || !g || !b || !a) {
    return std::nullopt;
  }
  return Color4d{*r, *g, *b, *a};
}

std::optional<double> DecodeScalar(const JsonValue& value) {
  if (const double* num = value.asNumber()) {
    return std::isfinite(*num) ? std::optional(*num) : std::nullopt;
  }
  const JsonValue::Array* arr = value.asArray();
  return (arr != nullptr && !arr->empty()) ? ReadFiniteNumber(&(*arr)[0]) : std::nullopt;
}

std::optional<Vector2d> DecodeVector2(const JsonValue& value) {
  const JsonValue::Array* arr = value.asArray();
  if (arr == nullptr || arr->size() < 2) {
    return std::nullopt;
  }
  const auto x = ReadFiniteNumber(&(*arr)[0]);
  const auto y = ReadFiniteNumber(&(*arr)[1]);
  return (x && y) ? std::optional<Vector2d>(Vector2d(*x, *y)) : std::nullopt;
}

std::optional<Color4d> DecodeColor(const JsonValue& value) {
  const JsonValue::Array* arr = value.asArray();
  if (arr == nullptr || arr->size() < 3) {
    return std::nullopt;
  }
  const auto r = ReadFiniteNumber(&(*arr)[0]);
  const auto g = ReadFiniteNumber(&(*arr)[1]);
  const auto b = ReadFiniteNumber(&(*arr)[2]);
  const auto a = (arr->size() >= 4) ? ReadFiniteNumber(&(*arr)[3]) : std::optional<double>(1.0);
  if (!r || !g || !b || !a) {
    return std::nullopt;
  }
  return Color4d{*r, *g, *b, *a};
}

std::optional<double> DecodeScalarAt(const JsonValue& value, std::size_t index) {
  if (const double* num = value.asNumber()) {
    return std::isfinite(*num) ? std::optional(*num) : std::nullopt;
  }
  const JsonValue::Array* arr = value.asArray();
  if (arr == nullptr || arr->empty()) {
    return std::nullopt;
  }
  const std::size_t clamped = index < arr->size() ? index : 0u;
  return ReadFiniteNumber(&(*arr)[clamped]);
}

std::size_t EaseComponentCount(const JsonValue* value) {
  if (value == nullptr) {
    return 0u;
  }
  const auto arraySize = [](const JsonValue* field) -> std::size_t {
    const auto* arr = field != nullptr ? field->asArray() : nullptr;
    return arr != nullptr ? arr->size() : 0u;
  };
  return std::max(arraySize(value->find("x")), arraySize(value->find("y")));
}

std::optional<Vector2d> DecodeEaseHandleAt(const JsonValue* xVal, const JsonValue* yVal,
                                           std::size_t index) {
  const auto x = xVal != nullptr ? DecodeScalarAt(*xVal, index) : std::nullopt;
  const auto y = yVal != nullptr ? DecodeScalarAt(*yVal, index) : std::nullopt;
  return (x && y) ? std::optional<Vector2d>(Vector2d(*x, *y)) : std::nullopt;
}

struct DecodedEaseHandles {
  Vector2d primary;
  std::optional<Vector2d> y;
  std::optional<Vector2d> z;
  std::optional<Vector2d> w;
};

DecodedEaseHandles DecodeEaseHandles(const JsonValue* value, Vector2d fallback) {
  DecodedEaseHandles out{.primary = fallback};
  if (value == nullptr) {
    return out;
  }
  const JsonValue* xVal = value->find("x");
  const JsonValue* yVal = value->find("y");
  if (const auto h0 = DecodeEaseHandleAt(xVal, yVal, 0u)) {
    out.primary = *h0;
  }
  const std::size_t count = EaseComponentCount(value);
  if (count >= 2u) {
    out.y = DecodeEaseHandleAt(xVal, yVal, 1u);
  }
  if (count >= 3u) {
    out.z = DecodeEaseHandleAt(xVal, yVal, 2u);
  }
  if (count >= 4u) {
    out.w = DecodeEaseHandleAt(xVal, yVal, 3u);
  }
  return out;
}

std::optional<std::vector<Vector2d>> DecodePointArray(const JsonValue* value,
                                                      std::size_t maxVertices) {
  if (value == nullptr) {
    return std::vector<Vector2d>{};
  }
  const JsonValue::Array* arr = value->asArray();
  if (arr == nullptr || arr->size() > maxVertices) {
    return std::nullopt;
  }
  std::vector<Vector2d> points;
  points.reserve(arr->size());
  for (const JsonValue& elem : *arr) {
    const auto pt = DecodeVector2(elem);
    if (!pt) {
      return std::nullopt;
    }
    points.push_back(*pt);
  }
  return points;
}

std::optional<BezierShape> DecodeBezierShape(const JsonValue& value, ParseContext& ctx) {
  const JsonValue* target = &value;
  if (const JsonValue::Array* arr = value.asArray()) {
    if (arr->empty()) {
      return std::nullopt;
    }
    target = &(*arr)[0];
  }
  if (!target->isObject()) {
    return std::nullopt;
  }
  auto vertices = DecodePointArray(target->find("v"), ctx.limits.maxVerticesPerShape);
  if (!vertices.has_value()) {
    ctx.error = LottieError{LottieError::Code::LimitExceeded,
                            "Shape vertices exceed limit or are malformed"};
    return std::nullopt;
  }
  if (vertices->size() > ctx.limits.maxTotalVertices - ctx.totalVertices) {
    ctx.error =
        LottieError{LottieError::Code::LimitExceeded, "Composition exceeds maximum total vertices"};
    return std::nullopt;
  }
  auto inTangents = DecodePointArray(target->find("i"), ctx.limits.maxVerticesPerShape);
  auto outTangents = DecodePointArray(target->find("o"), ctx.limits.maxVerticesPerShape);
  if (!inTangents.has_value() || !outTangents.has_value()) {
    ctx.error = LottieError{LottieError::Code::LimitExceeded,
                            "Shape tangents exceed limit or are malformed"};
    return std::nullopt;
  }
  inTangents->resize(vertices->size(), Vector2d::Zero());
  outTangents->resize(vertices->size(), Vector2d::Zero());
  ctx.totalVertices += vertices->size();
  ctx.addBytes(vertices->size() * sizeof(Vector2d) * 3u);
  return BezierShape{
      .vertices = std::move(*vertices),
      .inTangents = std::move(*inTangents),
      .outTangents = std::move(*outTangents),
      .closed = ReadBoolOr(target->find("c"), false),
  };
}

template <typename T>
struct ParsedKeyframeEntry {
  Keyframe<T> keyframe;
  bool hasStartValue = false;
};

template <typename T, typename DecodeFn>
ParsedKeyframeEntry<T> ParseKeyframe(const JsonValue& item, const T& defaultValue,
                                     ParseContext& ctx, DecodeFn&& decode) {
  ParsedKeyframeEntry<T> entry;
  Keyframe<T>& kf = entry.keyframe;
  kf.timeFrame = ReadFiniteNumberOr(item.find("t"), 0.0);
  kf.hold = ReadBoolOr(item.find("h"), false);
  const DecodedEaseHandles easeOut = DecodeEaseHandles(item.find("o"), {0.0, 0.0});
  const DecodedEaseHandles easeIn = DecodeEaseHandles(item.find("i"), {1.0, 1.0});
  kf.easeOut = easeOut.primary;
  kf.easeIn = easeIn.primary;
  kf.easeOutY = easeOut.y;
  kf.easeInY = easeIn.y;
  kf.easeOutZ = easeOut.z;
  kf.easeInZ = easeIn.z;
  kf.easeOutW = easeOut.w;
  kf.easeInW = easeIn.w;
  const JsonValue* startVal = item.find("s");
  entry.hasStartValue = (startVal != nullptr);
  kf.startValue = startVal ? decode(*startVal).value_or(defaultValue) : defaultValue;
  if (ctx.error.has_value()) {
    return entry;
  }
  if (const JsonValue* endVal = item.find("e")) {
    kf.endValue = decode(*endVal);
  }
  if constexpr (std::is_same_v<T, Vector2d>) {
    if (const JsonValue* toVal = item.find("to")) {
      kf.spatialOut = DecodeVector2(*toVal);
    }
    if (const JsonValue* tiVal = item.find("ti")) {
      kf.spatialIn = DecodeVector2(*tiVal);
    }
  }
  return entry;
}

template <typename T>
void FinalizeKeyframes(std::vector<ParsedKeyframeEntry<T>>& parsed,
                       std::vector<Keyframe<T>>& outKeyframes, ParseContext& ctx) {
  std::stable_sort(parsed.begin(), parsed.end(), [](const auto& a, const auto& b) {
    return a.keyframe.timeFrame < b.keyframe.timeFrame;
  });
  outKeyframes.reserve(parsed.size());
  // SPEC: Lottie keyframes may omit `s` on a terminal keyframe, reusing the prior endpoint.
  for (std::size_t i = 0; i < parsed.size(); ++i) {
    if (!parsed[i].hasStartValue && i > 0) {
      const Keyframe<T>& prev = outKeyframes[i - 1u];
      const T& inherited = prev.endValue.has_value() ? *prev.endValue : prev.startValue;
      if constexpr (std::is_same_v<T, BezierShape>) {
        if (inherited.vertices.size() > ctx.limits.maxTotalVertices - ctx.totalVertices) {
          ctx.error = LottieError{LottieError::Code::LimitExceeded,
                                  "Composition exceeds maximum total vertices"};
          return;
        }
        ctx.totalVertices += inherited.vertices.size();
        ctx.addBytes(inherited.vertices.size() * sizeof(Vector2d) * 3u);
      }
      parsed[i].keyframe.startValue = inherited;
    }
    outKeyframes.push_back(std::move(parsed[i].keyframe));
  }
}

template <typename T, typename DecodeFn>
std::optional<LottieError> ParseProperty(const JsonValue* json, Property<T>& out,
                                         const T& defaultValue, ParseContext& ctx,
                                         DecodeFn&& decode) {
  out.staticValue = defaultValue;
  out.animated = false;
  out.keyframes.clear();
  const JsonValue* k = (json != nullptr && json->isObject()) ? json->find("k") : nullptr;
  if (k == nullptr) {
    return std::nullopt;
  }
  if (!ReadBoolOr(json->find("a"), false)) {
    out.staticValue = decode(*k).value_or(defaultValue);
    return ctx.error;
  }
  const JsonValue::Array* list = k->asArray();
  if (list == nullptr) {
    return std::nullopt;
  }
  if (list->size() > ctx.limits.maxKeyframesPerProperty) {
    return LottieError{LottieError::Code::LimitExceeded, "Property exceeds maximum keyframe count"};
  }
  out.animated = true;
  std::vector<ParsedKeyframeEntry<T>> parsed;
  parsed.reserve(list->size());
  for (const JsonValue& item : *list) {
    if (item.isObject()) {
      parsed.push_back(ParseKeyframe(item, defaultValue, ctx, decode));
    }
    if (ctx.error.has_value()) {
      return ctx.error;
    }
  }
  FinalizeKeyframes(parsed, out.keyframes, ctx);
  if (ctx.error.has_value()) {
    return ctx.error;
  }
  ctx.addBytes(out.keyframes.size() * sizeof(Keyframe<T>));
  return std::nullopt;
}

std::optional<LottieError> ParseTransformPosition(const JsonValue* p, TransformProps& out,
                                                  ParseContext& ctx) {
  if (p != nullptr && p->isObject() && ReadBoolOr(p->find("s"), false)) {
    out.splitPosition = true;
    auto err = ParseProperty(p->find("x"), out.positionX, 0.0, ctx, DecodeScalar);
    return err ? err : ParseProperty(p->find("y"), out.positionY, 0.0, ctx, DecodeScalar);
  }
  return ParseProperty(p, out.position, Vector2d::Zero(), ctx, DecodeVector2);
}

std::optional<LottieError> ParseTransform(const JsonValue* json, TransformProps& out,
                                          ParseContext& ctx) {
  if (json == nullptr || !json->isObject()) {
    return std::nullopt;
  }
  if (auto err = ParseProperty(json->find("a"), out.anchor, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseTransformPosition(json->find("p"), out, ctx)) {
    return err;
  }
  if (auto err =
          ParseProperty(json->find("s"), out.scale, Vector2d(100.0, 100.0), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseProperty(json->find("r"), out.rotationDeg, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(json->find("o"), out.opacityPercent, 100.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(json->find("sk"), out.skewDeg, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  return ParseProperty(json->find("sa"), out.skewAxisDeg, 0.0, ctx, DecodeScalar);
}

std::optional<LottieError> ParseShapeItems(const JsonValue* arrayJson,
                                           std::vector<ShapeItem>& outItems, std::size_t groupDepth,
                                           std::size_t& layerShapeCount, ParseContext& ctx);

std::optional<LottieError> ParseGroupTransform(const JsonValue::Array& childArr,
                                               TransformProps& out, ParseContext& ctx) {
  const JsonValue* lastTransform = nullptr;
  for (const JsonValue& child : childArr) {
    if (child.isObject() && ReadStringOr(child.find("ty")) == "tr") {
      lastTransform = &child;
    }
  }
  return ParseTransform(lastTransform, out, ctx);
}

std::optional<LottieError> ParseGroupItem(const JsonValue& item, std::vector<ShapeItem>& outItems,
                                          std::size_t groupDepth, std::size_t& layerShapeCount,
                                          ParseContext& ctx) {
  if (groupDepth >= ctx.limits.maxGroupNestingDepth) {
    return LottieError{LottieError::Code::LimitExceeded,
                       "Shape group nesting exceeds maximum depth"};
  }
  auto group = std::make_unique<ShapeGroup>();
  group->name = ReadStringOr(item.find("nm"));
  group->hidden = ReadBoolOr(item.find("hd"), false);
  group->blendMode = ReadCheckedIntOr(item.find("bm"), 0);
  ctx.addBytes(sizeof(ShapeGroup) + group->name.size());
  const JsonValue* children = item.find("it");
  if (const JsonValue::Array* childArr = children != nullptr ? children->asArray() : nullptr) {
    if (auto err = ParseShapeItems(children, group->items, groupDepth + 1, layerShapeCount, ctx)) {
      return err;
    }
    if (auto err = ParseGroupTransform(*childArr, group->transform, ctx)) {
      return err;
    }
  }
  outItems.emplace_back(std::move(group));
  return std::nullopt;
}

std::optional<LottieError> ParseRectItem(const JsonValue& item, std::vector<ShapeItem>& outItems,
                                         ParseContext& ctx) {
  ShapeRect rect;
  rect.direction = ReadCheckedIntOr(item.find("d"), 1);
  if (auto err =
          ParseProperty(item.find("p"), rect.position, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("s"), rect.size, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("r"), rect.roundness, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  outItems.emplace_back(std::move(rect));
  return std::nullopt;
}

std::optional<LottieError> ParseEllipseItem(const JsonValue& item, std::vector<ShapeItem>& outItems,
                                            ParseContext& ctx) {
  ShapeEllipse ellipse;
  ellipse.direction = ReadCheckedIntOr(item.find("d"), 1);
  if (auto err =
          ParseProperty(item.find("p"), ellipse.position, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err =
          ParseProperty(item.find("s"), ellipse.size, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  outItems.emplace_back(std::move(ellipse));
  return std::nullopt;
}

std::optional<LottieError> ParsePolyStarItem(const JsonValue& item,
                                             std::vector<ShapeItem>& outItems, ParseContext& ctx) {
  ShapePolyStar star;
  star.starType = ReadCheckedIntOr(item.find("sy"), 1);
  star.direction = ReadCheckedIntOr(item.find("d"), 1);
  if (auto err = ParseProperty(item.find("pt"), star.points, 5.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err =
          ParseProperty(item.find("p"), star.position, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("r"), star.rotationDeg, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("ir"), star.innerRadius, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("or"), star.outerRadius, 50.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("is"), star.innerRoundness, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("os"), star.outerRoundness, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  outItems.emplace_back(std::move(star));
  return std::nullopt;
}

std::optional<LottieError> ParsePathItem(const JsonValue& item, std::vector<ShapeItem>& outItems,
                                         ParseContext& ctx) {
  ShapePath path;
  path.direction = ReadCheckedIntOr(item.find("d"), 1);
  auto bezier = [&](const JsonValue& v) { return DecodeBezierShape(v, ctx); };
  if (auto err = ParseProperty(item.find("ks"), path.path, BezierShape{}, ctx, bezier)) {
    return err;
  }
  outItems.emplace_back(std::move(path));
  return std::nullopt;
}

std::optional<LottieError> ParseFillItem(const JsonValue& item, std::vector<ShapeItem>& outItems,
                                         ParseContext& ctx) {
  ShapeFill fill;
  fill.hidden = ReadBoolOr(item.find("hd"), false);
  fill.blendMode = ReadCheckedIntOr(item.find("bm"), 0);
  const int rule = ReadCheckedIntOr(item.find("r"), 1);
  fill.fillRule = rule == 2 ? LottieFillRule::EvenOdd : LottieFillRule::NonZero;
  if (auto err = ParseProperty(item.find("c"), fill.color, Color4d{}, ctx, DecodeColor)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("o"), fill.opacityPercent, 100.0, ctx, DecodeScalar)) {
    return err;
  }
  outItems.emplace_back(std::move(fill));
  return std::nullopt;
}

std::optional<LottieError> ParseStrokeDashes(const JsonValue* dJson, std::vector<DashItem>& dashes,
                                             ParseContext& ctx) {
  const JsonValue::Array* dArr = dJson != nullptr ? dJson->asArray() : nullptr;
  if (dArr == nullptr) {
    return std::nullopt;
  }
  if (dArr->size() > kMaxDashesPerStroke) {
    return LottieError{LottieError::Code::LimitExceeded, "Stroke exceeds maximum dash entry count"};
  }
  for (const JsonValue& dItem : *dArr) {
    const std::string kind = dItem.isObject() ? ReadStringOr(dItem.find("n")) : std::string();
    if (kind != "d" && kind != "g" && kind != "o") {
      continue;
    }
    DashItem dash;
    dash.type = kind[0];
    if (auto err = ParseProperty(dItem.find("v"), dash.value, 0.0, ctx, DecodeScalar)) {
      return err;
    }
    ctx.addBytes(sizeof(DashItem));
    dashes.push_back(std::move(dash));
  }
  return std::nullopt;
}

std::optional<LottieError> ParseStrokeItem(const JsonValue& item, std::vector<ShapeItem>& outItems,
                                           ParseContext& ctx) {
  ShapeStroke stroke;
  stroke.hidden = ReadBoolOr(item.find("hd"), false);
  stroke.blendMode = ReadCheckedIntOr(item.find("bm"), 0);
  const int lc = ReadCheckedIntOr(item.find("lc"), 2);
  const int lj = ReadCheckedIntOr(item.find("lj"), 2);
  stroke.lineCap =
      lc == 1 ? LottieLineCap::Butt : (lc == 3 ? LottieLineCap::Square : LottieLineCap::Round);
  stroke.lineJoin =
      lj == 1 ? LottieLineJoin::Miter : (lj == 3 ? LottieLineJoin::Bevel : LottieLineJoin::Round);
  stroke.miterLimit = std::max(1.0, ReadFiniteNumberOr(item.find("ml"), 4.0));
  if (auto err = ParseProperty(item.find("c"), stroke.color, Color4d{}, ctx, DecodeColor)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("o"), stroke.opacityPercent, 100.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("w"), stroke.width, 1.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseStrokeDashes(item.find("d"), stroke.dashes, ctx)) {
    return err;
  }
  outItems.emplace_back(std::move(stroke));
  return std::nullopt;
}

std::optional<std::vector<double>> DecodeDoubleArray(const JsonValue& value,
                                                     std::size_t maxElements,
                                                     std::optional<LottieError>& limitError) {
  const JsonValue::Array* arr = value.asArray();
  if (arr == nullptr) {
    return std::nullopt;
  }
  if (arr->size() > maxElements) {
    limitError = LottieError{LottieError::Code::LimitExceeded,
                             "Gradient stop count exceeds configured limit"};
    return std::nullopt;
  }
  std::vector<double> values;
  values.reserve(arr->size());
  for (const JsonValue& elem : *arr) {
    const std::optional<double> num = ReadFiniteNumber(&elem);
    if (!num.has_value()) {
      return std::nullopt;
    }
    values.push_back(*num);
  }
  return values;
}

std::optional<LottieError> ParseGradientStops(const JsonValue* gJson, GradientStops& out,
                                              ParseContext& ctx) {
  if (gJson == nullptr || !gJson->isObject()) {
    return std::nullopt;
  }
  const int rawCount = ReadCheckedIntOr(gJson->find("p"), 0);
  const std::size_t maxStops = ctx.limits.maxGradientStops;
  if (rawCount < 0 || static_cast<std::size_t>(rawCount) > maxStops) {
    return LottieError{LottieError::Code::LimitExceeded,
                       "Gradient stop count exceeds configured limit"};
  }
  out.colorCount = static_cast<std::size_t>(rawCount);
  if (out.colorCount > std::numeric_limits<std::size_t>::max() / 4u ||
      maxStops > (std::numeric_limits<std::size_t>::max() - out.colorCount * 4u) / 2u) {
    return LottieError{LottieError::Code::LimitExceeded,
                       "Gradient stop count overflows maximum buffer size"};
  }
  // SPEC: `g.p` counts RGB stops only; opacity stops form a separate track bounded by the limit.
  const std::size_t maxStopDoubles = out.colorCount * 4u + maxStops * 2u;
  std::optional<LottieError> limitError;
  auto decodeStops = [maxStopDoubles, &limitError](const JsonValue& v) {
    return DecodeDoubleArray(v, maxStopDoubles, limitError);
  };
  auto err = ParseProperty(gJson->find("k"), out.data, std::vector<double>{}, ctx, decodeStops);
  if (limitError.has_value()) {
    return limitError;
  }
  if (!err.has_value()) {
    std::size_t totalDoubles = out.data.staticValue.size();
    for (const auto& kf : out.data.keyframes) {
      totalDoubles += kf.startValue.size() + (kf.endValue ? kf.endValue->size() : 0u);
    }
    ctx.addBytes(totalDoubles * sizeof(double));
  }
  return err;
}

std::optional<LottieError> ParseGradientFillItem(const JsonValue& item,
                                                 std::vector<ShapeItem>& outItems,
                                                 ParseContext& ctx) {
  ShapeGradientFill fill;
  fill.hidden = ReadBoolOr(item.find("hd"), false);
  fill.blendMode = ReadCheckedIntOr(item.find("bm"), 0);
  fill.type = ReadCheckedIntOr(item.find("t"), 1) == 2 ? LottieGradientType::Radial
                                                       : LottieGradientType::Linear;
  fill.fillRule =
      ReadCheckedIntOr(item.find("r"), 1) == 2 ? LottieFillRule::EvenOdd : LottieFillRule::NonZero;
  if (auto err = ParseProperty(item.find("o"), fill.opacityPercent, 100.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err =
          ParseProperty(item.find("s"), fill.startPoint, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err =
          ParseProperty(item.find("e"), fill.endPoint, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("h"), fill.highlightLength, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("a"), fill.highlightAngleDeg, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseGradientStops(item.find("g"), fill.stops, ctx)) {
    return err;
  }
  outItems.emplace_back(std::move(fill));
  return std::nullopt;
}

void ApplyStrokeLineStyle(const JsonValue& item, LottieLineCap& cap, LottieLineJoin& join,
                          double& miterLimit) {
  const int lc = ReadCheckedIntOr(item.find("lc"), 2);
  const int lj = ReadCheckedIntOr(item.find("lj"), 2);
  cap = lc == 1 ? LottieLineCap::Butt : (lc == 3 ? LottieLineCap::Square : LottieLineCap::Round);
  join =
      lj == 1 ? LottieLineJoin::Miter : (lj == 3 ? LottieLineJoin::Bevel : LottieLineJoin::Round);
  miterLimit = std::max(1.0, ReadFiniteNumberOr(item.find("ml"), 4.0));
}

std::optional<LottieError> ParseGradientStrokeGeometry(const JsonValue& item,
                                                       ShapeGradientStroke& stroke,
                                                       ParseContext& ctx) {
  if (auto err =
          ParseProperty(item.find("s"), stroke.startPoint, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err =
          ParseProperty(item.find("e"), stroke.endPoint, Vector2d::Zero(), ctx, DecodeVector2)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("h"), stroke.highlightLength, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  return ParseProperty(item.find("a"), stroke.highlightAngleDeg, 0.0, ctx, DecodeScalar);
}

std::optional<LottieError> ParseGradientStrokeItem(const JsonValue& item,
                                                   std::vector<ShapeItem>& outItems,
                                                   ParseContext& ctx) {
  ShapeGradientStroke stroke;
  stroke.hidden = ReadBoolOr(item.find("hd"), false);
  stroke.blendMode = ReadCheckedIntOr(item.find("bm"), 0);
  stroke.type = ReadCheckedIntOr(item.find("t"), 1) == 2 ? LottieGradientType::Radial
                                                         : LottieGradientType::Linear;
  ApplyStrokeLineStyle(item, stroke.lineCap, stroke.lineJoin, stroke.miterLimit);
  if (auto err = ParseProperty(item.find("o"), stroke.opacityPercent, 100.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("w"), stroke.width, 1.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseGradientStrokeGeometry(item, stroke, ctx)) {
    return err;
  }
  if (auto err = ParseGradientStops(item.find("g"), stroke.stops, ctx)) {
    return err;
  }
  if (auto err = ParseStrokeDashes(item.find("d"), stroke.dashes, ctx)) {
    return err;
  }
  outItems.emplace_back(std::move(stroke));
  return std::nullopt;
}

std::optional<LottieError> ParseTrimPathItem(const JsonValue& item,
                                             std::vector<ShapeItem>& outItems, ParseContext& ctx) {
  ShapeTrimPath trim;
  trim.hidden = ReadBoolOr(item.find("hd"), false);
  trim.mode = ReadCheckedIntOr(item.find("m"), 1) == 2 ? LottieTrimMode::Individually
                                                       : LottieTrimMode::Simultaneously;
  if (auto err = ParseProperty(item.find("s"), trim.startPercent, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("e"), trim.endPercent, 100.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("o"), trim.offsetDeg, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  outItems.emplace_back(std::move(trim));
  return std::nullopt;
}

std::optional<LottieError> ParseRepeaterItem(const JsonValue& item,
                                             std::vector<ShapeItem>& outItems, ParseContext& ctx) {
  ShapeRepeater rep;
  rep.hidden = ReadBoolOr(item.find("hd"), false);
  rep.order = ReadCheckedIntOr(item.find("m"), 1) == 2 ? LottieRepeaterOrder::Above
                                                       : LottieRepeaterOrder::Below;
  if (auto err = ParseProperty(item.find("c"), rep.copies, 1.0, ctx, DecodeScalar)) {
    return err;
  }
  if (auto err = ParseProperty(item.find("o"), rep.offset, 0.0, ctx, DecodeScalar)) {
    return err;
  }
  if (const JsonValue* tr = item.find("tr")) {
    if (auto err = ParseTransform(tr, rep.transform, ctx)) {
      return err;
    }
    if (auto err =
            ParseProperty(tr->find("so"), rep.startOpacityPercent, 100.0, ctx, DecodeScalar)) {
      return err;
    }
    if (auto err = ParseProperty(tr->find("eo"), rep.endOpacityPercent, 100.0, ctx, DecodeScalar)) {
      return err;
    }
  }
  outItems.emplace_back(std::move(rep));
  return std::nullopt;
}

std::optional<LottieError> ParsePaintOrModifierItem(std::string_view type, const JsonValue& item,
                                                    std::vector<ShapeItem>& outItems,
                                                    ParseContext& ctx) {
  if (type == "fl") {
    return ParseFillItem(item, outItems, ctx);
  }
  if (type == "st") {
    return ParseStrokeItem(item, outItems, ctx);
  }
  if (type == "gf") {
    return ParseGradientFillItem(item, outItems, ctx);
  }
  if (type == "gs") {
    return ParseGradientStrokeItem(item, outItems, ctx);
  }
  if (type == "tm") {
    return ParseTrimPathItem(item, outItems, ctx);
  }
  if (type == "rp") {
    return ParseRepeaterItem(item, outItems, ctx);
  }
  return std::nullopt;
}

bool IsGeometryShapeType(std::string_view type) {
  return type == "rc" || type == "el" || type == "sr" || type == "sh";
}

std::optional<LottieError> ParseSingleShapeItem(const JsonValue& item,
                                                std::vector<ShapeItem>& outItems,
                                                std::size_t groupDepth,
                                                std::size_t& layerShapeCount, ParseContext& ctx) {
  const std::string type = ReadStringOr(item.find("ty"));
  if (type == "gr") {
    return ParseGroupItem(item, outItems, groupDepth, layerShapeCount, ctx);
  }
  // SPEC: Lottie Animation Format (Shapes): hidden geometry must not contribute to rendering.
  if (IsGeometryShapeType(type) && ReadBoolOr(item.find("hd"), false)) {
    return std::nullopt;
  }
  if (type == "rc") {
    return ParseRectItem(item, outItems, ctx);
  }
  if (type == "el") {
    return ParseEllipseItem(item, outItems, ctx);
  }
  if (type == "sr") {
    return ParsePolyStarItem(item, outItems, ctx);
  }
  if (type == "sh") {
    return ParsePathItem(item, outItems, ctx);
  }
  return ParsePaintOrModifierItem(type, item, outItems, ctx);
}

std::optional<LottieError> ParseShapeItems(const JsonValue* arrayJson,
                                           std::vector<ShapeItem>& outItems, std::size_t groupDepth,
                                           std::size_t& layerShapeCount, ParseContext& ctx) {
  const JsonValue::Array* list = arrayJson != nullptr ? arrayJson->asArray() : nullptr;
  if (list == nullptr) {
    return std::nullopt;
  }
  for (const JsonValue& item : *list) {
    if (!item.isObject()) {
      continue;
    }
    if (layerShapeCount >= ctx.limits.maxShapesPerLayer ||
        ctx.totalShapes >= ctx.limits.maxTotalShapes) {
      return LottieError{LottieError::Code::LimitExceeded,
                         "Composition exceeds maximum shape item count"};
    }
    ++layerShapeCount;
    ++ctx.totalShapes;
    ctx.addBytes(sizeof(ShapeItem));
    if (auto err = ParseSingleShapeItem(item, outItems, groupDepth, layerShapeCount, ctx)) {
      return err;
    }
  }
  return std::nullopt;
}

LayerType DecodeLayerType(int ty) {
  switch (ty) {
    case 0: return LayerType::Precomp;
    case 1: return LayerType::Solid;
    case 2: return LayerType::Image;
    case 3: return LayerType::Null;
    case 4: return LayerType::Shape;
    case 5: return LayerType::Text;
    default: return LayerType::Unsupported;
  }
}

std::optional<LottieError> ReadLayerIds(const JsonValue& item, Layer& layer) {
  if (const JsonValue* indVal = item.find("ind")) {
    const std::optional<int> ind = ReadCheckedInt(indVal);
    if (!ind.has_value()) {
      return LottieError{LottieError::Code::InvalidSchema,
                         "Layer 'ind' must be a finite 32-bit integer"};
    }
    layer.index = *ind;
  }
  if (const JsonValue* parentVal = item.find("parent")) {
    const std::optional<int> parent = ReadCheckedInt(parentVal);
    if (!parent.has_value()) {
      return LottieError{LottieError::Code::InvalidSchema,
                         "Layer 'parent' must be a finite 32-bit integer"};
    }
    layer.parentIndex = *parent;
  }
  return std::nullopt;
}

LottieMaskMode DecodeMaskMode(std::string_view mode) {
  if (mode == "a") {
    return LottieMaskMode::Add;
  }
  if (mode == "s") {
    return LottieMaskMode::Subtract;
  }
  if (mode == "i") {
    return LottieMaskMode::Intersect;
  }
  if (mode == "f") {
    return LottieMaskMode::Difference;
  }
  if (mode == "d") {
    return LottieMaskMode::Darken;
  }
  if (mode == "l") {
    return LottieMaskMode::Lighten;
  }
  return LottieMaskMode::None;
}

LottieMatteType DecodeMatteType(int tt) {
  switch (tt) {
    case 1: return LottieMatteType::Alpha;
    case 2: return LottieMatteType::AlphaInverted;
    case 3: return LottieMatteType::Luma;
    case 4: return LottieMatteType::LumaInverted;
    default: return LottieMatteType::None;
  }
}

std::optional<LottieError> ParseMasks(const JsonValue* masksJson, std::vector<LottieMask>& out,
                                      ParseContext& ctx) {
  if (masksJson == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* list = masksJson->asArray();
  if (list == nullptr) {
    return std::nullopt;
  }
  if (list->size() > ctx.limits.maxMasksPerLayer) {
    return LottieError{LottieError::Code::LimitExceeded, "Layer exceeds maximum mask count"};
  }
  out.reserve(list->size());
  auto bezier = [&](const JsonValue& v) { return DecodeBezierShape(v, ctx); };
  for (const JsonValue& item : *list) {
    if (!item.isObject()) {
      continue;
    }
    LottieMask mask;
    mask.mode = DecodeMaskMode(ReadStringOr(item.find("mode"), "a"));
    if (mask.mode == LottieMaskMode::Darken) {
      return LottieError{LottieError::Code::UnsupportedFeature,
                         "Darken mask mode ('d') is not supported"};
    }
    if (mask.mode == LottieMaskMode::Lighten) {
      return LottieError{LottieError::Code::UnsupportedFeature,
                         "Lighten mask mode ('l') is not supported"};
    }
    mask.inverted = ReadBoolOr(item.find("inv"), false);
    if (auto err = ParseProperty(item.find("pt"), mask.path, BezierShape{}, ctx, bezier)) {
      return err;
    }
    if (auto err = ParseProperty(item.find("o"), mask.opacityPercent, 100.0, ctx, DecodeScalar)) {
      return err;
    }
    ctx.addBytes(sizeof(LottieMask));
    out.push_back(std::move(mask));
  }
  return std::nullopt;
}

std::optional<LottieError> ParseSingleLayer(const JsonValue& item, Layer& layer,
                                            ParseContext& ctx) {
  if (auto err = ReadLayerIds(item, layer)) {
    return err;
  }
  layer.type = DecodeLayerType(ReadCheckedIntOr(item.find("ty"), 255));
  layer.name = ReadStringOr(item.find("nm"));
  layer.hidden = ReadBoolOr(item.find("hd"), false);
  layer.blendMode = ReadCheckedIntOr(item.find("bm"), 0);
  layer.matteType = DecodeMatteType(ReadCheckedIntOr(item.find("tt"), 0));
  layer.isMatteSource = ReadCheckedIntOr(item.find("td"), 0) == 1;
  if (const JsonValue* tpVal = item.find("tp")) {
    const std::optional<int> tp = ReadCheckedInt(tpVal);
    if (!tp.has_value()) {
      return LottieError{LottieError::Code::InvalidSchema,
                         "Layer 'tp' must be a finite 32-bit integer"};
    }
    layer.matteTargetIndex = *tp;
  }
  layer.inPoint = ReadFiniteNumberOr(item.find("ip"), 0.0);
  layer.outPoint = ReadFiniteNumberOr(item.find("op"), 0.0);
  layer.startTime = ReadFiniteNumberOr(item.find("st"), 0.0);
  const double rawStretch = ReadFiniteNumberOr(item.find("sr"), 1.0);
  layer.timeStretch = (rawStretch == 0.0) ? 1.0 : rawStretch;
  layer.refId = ReadStringOr(item.find("refId"));
  if (auto err = ParseTransform(item.find("ks"), layer.transform, ctx)) {
    return err;
  }
  if (auto err = ParseMasks(item.find("masksProperties"), layer.masks, ctx)) {
    return err;
  }
  if (layer.type == LayerType::Solid) {
    layer.solidWidth =
        std::clamp(ReadFiniteNumberOr(item.find("sw"), 0.0), 0.0, ctx.limits.maxDimension);
    layer.solidHeight =
        std::clamp(ReadFiniteNumberOr(item.find("sh"), 0.0), 0.0, ctx.limits.maxDimension);
    layer.solidColor = ParseHexColor(ReadStringOr(item.find("sc"))).value_or(Color4d{});
  } else if (layer.type == LayerType::Precomp) {
    layer.precompWidth =
        std::clamp(ReadFiniteNumberOr(item.find("w"), 0.0), 0.0, ctx.limits.maxDimension);
    layer.precompHeight =
        std::clamp(ReadFiniteNumberOr(item.find("h"), 0.0), 0.0, ctx.limits.maxDimension);
    if (const JsonValue* tm = item.find("tm")) {
      layer.hasTimeRemap = true;
      return ParseProperty(tm, layer.timeRemap, 0.0, ctx, DecodeScalar);
    }
  } else if (layer.type == LayerType::Shape) {
    std::size_t layerShapeCount = 0;
    return ParseShapeItems(item.find("shapes"), layer.shapes, 0u, layerShapeCount, ctx);
  }
  return std::nullopt;
}

bool HasCycleIterative(const std::vector<Layer>& layers,
                       const std::unordered_map<int, std::size_t>& indexToSlot) {
  std::vector<std::uint8_t> color(layers.size(), 0u);
  std::vector<std::size_t> chain;
  for (std::size_t start = 0; start < layers.size(); ++start) {
    if (color[start] != 0u) {
      continue;
    }
    chain.clear();
    std::optional<std::size_t> slot = start;
    while (slot.has_value() && color[*slot] == 0u) {
      color[*slot] = 1u;
      chain.push_back(*slot);
      const std::optional<int> parentIdx = layers[*slot].parentIndex;
      if (!parentIdx.has_value()) {
        slot = std::nullopt;
        break;
      }
      const auto it = indexToSlot.find(*parentIdx);
      slot = (it != indexToSlot.end()) ? std::optional(it->second) : std::nullopt;
    }
    if (slot.has_value() && color[*slot] == 1u) {
      return true;
    }
    for (std::size_t visitedSlot : chain) {
      color[visitedSlot] = 2u;
    }
  }
  return false;
}

std::unordered_map<int, std::size_t> BuildLayerIndexMap(const std::vector<Layer>& layers) {
  std::unordered_map<int, std::size_t> indexToSlot;
  indexToSlot.reserve(layers.size());
  for (std::size_t i = 0; i < layers.size(); ++i) {
    indexToSlot.try_emplace(layers[i].index, i);
  }
  return indexToSlot;
}

std::optional<LottieError> ParseLayers(const JsonValue* layersJson, std::vector<Layer>& outLayers,
                                       std::unordered_map<int, std::size_t>* outIndexMap,
                                       ParseContext& ctx) {
  if (layersJson == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* list = layersJson->asArray();
  if (list == nullptr) {
    return LottieError{LottieError::Code::InvalidSchema, "'layers' must be a JSON array"};
  }
  if (list->size() > ctx.limits.maxLayers - ctx.totalLayers) {
    return LottieError{LottieError::Code::LimitExceeded, "Composition exceeds maximum layer count"};
  }
  outLayers.reserve(list->size());
  for (const JsonValue& item : *list) {
    if (!item.isObject()) {
      continue;
    }
    Layer layer;
    if (auto err = ParseSingleLayer(item, layer, ctx)) {
      return err;
    }
    ++ctx.totalLayers;
    ctx.addBytes(sizeof(Layer) + layer.name.size() + layer.refId.size());
    outLayers.push_back(std::move(layer));
  }
  std::unordered_map<int, std::size_t> indexToSlot = BuildLayerIndexMap(outLayers);
  // INVARIANT: Reject cyclic parent references in O(L) so frame traversal terminates.
  if (HasCycleIterative(outLayers, indexToSlot)) {
    return LottieError{LottieError::Code::CyclicParent, "Layer parent chain contains a cycle"};
  }
  if (outIndexMap != nullptr) {
    *outIndexMap = std::move(indexToSlot);
  }
  return std::nullopt;
}

bool ReserveImageBytes(std::uint32_t width, std::uint32_t height, ParseContext& ctx,
                       std::size_t& outBytes) {
  if (width == 0 || height == 0) {
    return false;
  }
  if (width == 0 || height == 0 || width > static_cast<std::uint32_t>(svg::kMaxImageDimension) ||
      height > static_cast<std::uint32_t>(svg::kMaxImageDimension)) {
    return false;
  }
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
  if (pixels > ctx.limits.maxImagePixels || pixels > ctx.limits.maxTotalImageBytes / 4u) {
    return false;
  }
  const std::size_t bytes = static_cast<std::size_t>(pixels * 4u);
  if (bytes > ctx.limits.maxTotalImageBytes - ctx.totalImageBytes) {
    return false;
  }
  ctx.totalImageBytes += bytes;
  ctx.addBytes(bytes);
  outBytes = bytes;
  return true;
}

std::optional<svg::ImageResource> TryDecodePng(std::span<const std::uint8_t> bytes,
                                               ParseContext& ctx) {
  const auto sizeResult = PngDecoder::ReadSize(bytes);
  const auto* size = std::get_if<PngDecoder::Size>(&sizeResult);
  std::size_t outBytes = 0;
  if (size == nullptr || !ReserveImageBytes(size->width, size->height, ctx, outBytes)) {
    return std::nullopt;
  }
  svg::ImageResource image;
  image.width = static_cast<int>(size->width);
  image.height = static_cast<int>(size->height);
  image.data.resize(outBytes);
  if (PngDecoder::Decode(bytes, image.data).has_value()) {
    ctx.totalImageBytes -= outBytes;
    ctx.retainedBytes = ctx.retainedBytes >= outBytes ? ctx.retainedBytes - outBytes : 0u;
    return std::nullopt;
  }
  return image;
}

std::optional<svg::ImageResource> TryDecodeJpeg(std::span<const std::uint8_t> bytes,
                                                ParseContext& ctx) {
  const auto headerResult = JpegDecoder::ReadHeader(bytes);
  const auto* header = std::get_if<JpegDecoder::Header>(&headerResult);
  std::size_t outBytes = 0;
  if (header == nullptr || header->workingBytes > ctx.limits.maxTotalImageBytes ||
      !ReserveImageBytes(header->width, header->height, ctx, outBytes)) {
    return std::nullopt;
  }
  svg::ImageResource image;
  image.width = static_cast<int>(header->width);
  image.height = static_cast<int>(header->height);
  image.data.resize(outBytes);
  if (JpegDecoder::Decode(bytes, image.data, ctx.limits.maxTotalImageBytes).has_value()) {
    ctx.totalImageBytes -= outBytes;
    ctx.retainedBytes = ctx.retainedBytes >= outBytes ? ctx.retainedBytes - outBytes : 0u;
    return std::nullopt;
  }
  return image;
}

std::optional<svg::ImageResource> TryDecodeEmbeddedImage(const JsonValue& item, ParseContext& ctx) {
  if (ReadCheckedIntOr(item.find("e"), 0) != 1) {
    return std::nullopt;
  }
  const std::string p = ReadStringOr(item.find("p"));
  constexpr std::string_view kPngPrefix = "data:image/png;base64,";
  constexpr std::string_view kJpegPrefix = "data:image/jpeg;base64,";
  bool isPng = false;
  std::string_view b64;
  if (p.starts_with(kPngPrefix)) {
    isPng = true;
    b64 = std::string_view(p).substr(kPngPrefix.size());
  } else if (p.starts_with(kJpegPrefix)) {
    b64 = std::string_view(p).substr(kJpegPrefix.size());
  } else {
    return std::nullopt;
  }
  auto decoded = DecodeBase64Data(b64);
  if (decoded.hasError()) {
    return std::nullopt;
  }
  const std::span<const std::uint8_t> raw(decoded.result());
  return isPng ? TryDecodePng(raw, ctx) : TryDecodeJpeg(raw, ctx);
}

std::optional<LottieError> ParseAssets(const JsonValue* assetsJson, std::vector<Asset>& outAssets,
                                       std::unordered_map<std::string, std::size_t>& assetIdToSlot,
                                       ParseContext& ctx) {
  if (assetsJson == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* list = assetsJson->asArray();
  if (list == nullptr) {
    return LottieError{LottieError::Code::InvalidSchema, "'assets' must be a JSON array"};
  }
  if (list->size() > ctx.limits.maxAssets) {
    return LottieError{LottieError::Code::LimitExceeded, "Composition exceeds maximum asset count"};
  }
  outAssets.reserve(list->size());
  for (const JsonValue& item : *list) {
    if (!item.isObject()) {
      continue;
    }
    Asset asset;
    asset.id = ReadStringOr(item.find("id"));
    asset.width = std::clamp(ReadFiniteNumberOr(item.find("w"), 0.0), 0.0, ctx.limits.maxDimension);
    asset.height =
        std::clamp(ReadFiniteNumberOr(item.find("h"), 0.0), 0.0, ctx.limits.maxDimension);
    if (const JsonValue* layers = item.find("layers")) {
      asset.isPrecomp = true;
      if (auto err = ParseLayers(layers, asset.layers, &asset.layerIndexToSlot, ctx)) {
        return err;
      }
    } else {
      asset.image = TryDecodeEmbeddedImage(item, ctx);
    }
    if (!asset.id.empty()) {
      assetIdToSlot.try_emplace(asset.id, outAssets.size());
    }
    ctx.addBytes(sizeof(Asset) + asset.id.size());
    outAssets.push_back(std::move(asset));
  }
  return std::nullopt;
}

LottieError::Code MapJsonErrorCode(JsonError::Code code) {
  switch (code) {
    case JsonError::Code::InputTooLarge:
    case JsonError::Code::NestingTooDeep:
    case JsonError::Code::TooManyNodes:
    case JsonError::Code::StringTooLong:
    case JsonError::Code::TotalStringsTooLarge:
    case JsonError::Code::TooManyObjectMembers:
    case JsonError::Code::TooManyArrayElements: return LottieError::Code::LimitExceeded;
    default: return LottieError::Code::InvalidJson;
  }
}

std::optional<LottieError> ValidateCompositionTiming(const JsonValue& root,
                                                     const LottieLimits& limits,
                                                     AnimationData& out) {
  const auto fr = ReadFiniteNumber(root.find("fr"));
  const auto ip = ReadFiniteNumber(root.find("ip"));
  const auto op = ReadFiniteNumber(root.find("op"));
  if (!fr || !ip || !op) {
    return LottieError{LottieError::Code::InvalidSchema,
                       "Lottie composition requires finite numeric 'fr', 'ip', and 'op'"};
  }
  if (*fr <= 0.0 || *fr > limits.maxFrameRate) {
    return LottieError{LottieError::Code::LimitExceeded, "Lottie frame rate is out of bounds"};
  }
  if (*op < *ip) {
    return LottieError{LottieError::Code::InvalidSchema,
                       "Lottie 'op' must be greater than or equal to 'ip'"};
  }
  const double duration = (*op - *ip) / *fr;
  if (!std::isfinite(duration)) {
    return LottieError{LottieError::Code::NonFiniteValue,
                       "Lottie composition duration is not finite"};
  }
  if (duration > limits.maxDurationSeconds) {
    return LottieError{LottieError::Code::LimitExceeded,
                       "Lottie composition duration exceeds limit"};
  }
  out.frameRate = *fr;
  out.inPoint = *ip;
  out.outPoint = *op;
  return std::nullopt;
}

std::optional<LottieError> ValidateCompositionHeader(const JsonValue& root,
                                                     const LottieLimits& limits,
                                                     AnimationData& out) {
  const auto w = ReadFiniteNumber(root.find("w"));
  const auto h = ReadFiniteNumber(root.find("h"));
  if (!w || !h) {
    return LottieError{LottieError::Code::InvalidSchema,
                       "Lottie composition requires finite numeric 'w' and 'h'"};
  }
  if (*w < kMinDimension || *h < kMinDimension || *w > limits.maxDimension ||
      *h > limits.maxDimension) {
    return LottieError{LottieError::Code::LimitExceeded,
                       "Lottie composition dimensions are out of bounds"};
  }
  out.width = *w;
  out.height = *h;
  return ValidateCompositionTiming(root, limits, out);
}

}  // namespace

std::variant<AnimationData, LottieError> ParseLottieJson(std::span<const std::uint8_t> bytes,
                                                         const LottieLimits& limits) {
  if (bytes.size() > limits.maxInputBytes) {
    return LottieError{LottieError::Code::InputTooLarge, "Lottie JSON exceeds maximum byte size"};
  }
  const JsonLimits jsonLimits{
      .maxBytes = limits.maxInputBytes,
      .maxDepth = limits.maxJsonDepth,
      .maxNodes = limits.maxJsonNodes,
      .maxStringBytes = limits.maxJsonStringBytes,
      .maxTotalStringBytes = limits.maxTotalStringBytes,
      .maxObjectMembers = limits.maxObjectMembers,
      .maxArrayElements = limits.maxArrayElements,
  };
  const JsonResult jsonResult = ParseJson(BytesToStringView(bytes), jsonLimits);
  if (const JsonError* err = std::get_if<JsonError>(&jsonResult)) {
    return LottieError{MapJsonErrorCode(err->code), err->message, err->offset};
  }
  const JsonValue& root = std::get<JsonValue>(jsonResult);
  if (!root.isObject()) {
    return LottieError{LottieError::Code::InvalidSchema, "Lottie root must be a JSON object"};
  }
  AnimationData data;
  if (auto err = ValidateCompositionHeader(root, limits, data)) {
    return *err;
  }
  data.version = RcString(ReadStringOr(root.find("v")));
  data.name = RcString(ReadStringOr(root.find("nm")));
  data.maxVerticesPerShape = limits.maxVerticesPerShape;
  data.maxDrawCallsPerFrame = limits.maxDrawCallsPerFrame;
  data.maxPrecompDepth = limits.maxPrecompDepth;
  data.maxRepeaterCopies = limits.maxRepeaterCopies;
  data.maxGradientStops = limits.maxGradientStops;
  ParseContext ctx{.limits = limits};
  ctx.addBytes(sizeof(AnimationData) + data.version.size() + data.name.size());
  if (auto err = ParseAssets(root.find("assets"), data.assets, data.assetIdToSlot, ctx)) {
    return *err;
  }
  if (auto err = ParseLayers(root.find("layers"), data.layers, &data.layerIndexToSlot, ctx)) {
    return *err;
  }
  data.retainedBytes = ctx.retainedBytes;
  return data;
}

}  // namespace donner::lottie
