#include "donner/script/DomGeometry.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/FormatNumber.h"
#include "donner/base/Vector2.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/svg/SVGGeometryElement.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGPathElement.h"
#include "donner/svg/SVGSVGElement.h"

namespace donner::script {

namespace {

bool DefineNumberProperty(JSContext* context, JSValueConst object, const char* name, double value) {
  return JS_DefinePropertyValueStr(context, object, name, JS_NewFloat64(context, value),
                                   JS_PROP_C_W_E) >= 0;
}

bool RequireObjectReceiver(JSContext* context, JSValueConst value) {
  if (JS_IsObject(value)) {
    return true;
  }
  JS_ThrowTypeError(context, "Illegal invocation");
  return false;
}

bool ReadOptionalNumber(JSContext* context, JSValueConst object, const char* name,
                        double defaultValue, double& outValue) {
  const JSValue property = JS_GetPropertyStr(context, object, name);
  if (JS_IsException(property)) {
    return false;
  }
  if (JS_IsUndefined(property)) {
    outValue = defaultValue;
    return true;
  }
  const bool ok = JS_ToFloat64(context, &outValue, property) >= 0;
  JS_FreeValue(context, property);
  return ok;
}

bool ReadOptionalNumberArg(DomCall& call, std::size_t index, double defaultValue,
                           double& outValue) {
  const JSValueConst value = call.argument(index);
  if (JS_IsUndefined(value)) {
    outValue = defaultValue;
    return true;
  }
  return JS_ToFloat64(call.context(), &outValue, value) >= 0;
}

bool ReadOptionalBool(JSContext* context, JSValueConst object, const char* name, bool defaultValue,
                      bool& outValue) {
  const JSValue property = JS_GetPropertyStr(context, object, name);
  if (JS_IsException(property)) {
    return false;
  }
  if (JS_IsUndefined(property)) {
    outValue = defaultValue;
    return true;
  }
  const int boolean = JS_ToBool(context, property);
  JS_FreeValue(context, property);
  if (boolean < 0) {
    return false;
  }
  outValue = boolean != 0;
  return true;
}

bool PopulateRectObject(JSContext* context, JSValueConst object, double x, double y, double width,
                        double height) {
  return DefineNumberProperty(context, object, "x", x) &&
         DefineNumberProperty(context, object, "y", y) &&
         DefineNumberProperty(context, object, "width", width) &&
         DefineNumberProperty(context, object, "height", height);
}

bool ReadBoundingBoxOptions(JSContext* context, JSValueConst value,
                            svg::SVGBoundingBoxOptions& outOptions) {
  outOptions = svg::SVGBoundingBoxOptions{};
  if (JS_IsUndefined(value) || JS_IsNull(value)) {
    return true;
  }
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "Argument is not an SVGBoundingBoxOptions object");
    return false;
  }
  return ReadOptionalBool(context, value, "fill", true, outOptions.fill) &&
         ReadOptionalBool(context, value, "stroke", false, outOptions.stroke) &&
         ReadOptionalBool(context, value, "markers", false, outOptions.markers) &&
         ReadOptionalBool(context, value, "clipped", false, outOptions.clipped);
}

bool PopulatePointObject(JSContext* context, JSValueConst object, double x, double y, double z,
                         double w) {
  return DefineNumberProperty(context, object, "x", x) &&
         DefineNumberProperty(context, object, "y", y) &&
         DefineNumberProperty(context, object, "z", z) &&
         DefineNumberProperty(context, object, "w", w);
}

bool PopulateMatrixObject(JSContext* context, JSValueConst object, const Transform2d& matrix) {
  return DefineNumberProperty(context, object, "a", matrix.data[0]) &&
         DefineNumberProperty(context, object, "b", matrix.data[1]) &&
         DefineNumberProperty(context, object, "c", matrix.data[2]) &&
         DefineNumberProperty(context, object, "d", matrix.data[3]) &&
         DefineNumberProperty(context, object, "e", matrix.data[4]) &&
         DefineNumberProperty(context, object, "f", matrix.data[5]);
}

JSValue NewConstructorInstance(JSContext* context, JSValueConst newTarget,
                               GeometryInterface fallback) {
  const JSValue proto = JS_GetPropertyStr(context, newTarget, "prototype");
  if (JS_IsException(proto)) {
    return proto;
  }
  if (!JS_IsObject(proto)) {
    JS_FreeValue(context, proto);
    return JS_NewObjectProto(context, DomObjects::Of(context).geometryPrototype(fallback));
  }
  const JSValue instance = JS_NewObjectProto(context, proto);
  JS_FreeValue(context, proto);
  return instance;
}

bool ReadMatrixInit(JSContext* context, JSValueConst value, Transform2d& outMatrix) {
  outMatrix = Transform2d();
  if (JS_IsUndefined(value) || JS_IsNull(value)) {
    return true;
  }
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "Argument is not a DOMMatrixInit object");
    return false;
  }
  return ReadOptionalNumber(context, value, "a", 1.0, outMatrix.data[0]) &&
         ReadOptionalNumber(context, value, "b", 0.0, outMatrix.data[1]) &&
         ReadOptionalNumber(context, value, "c", 0.0, outMatrix.data[2]) &&
         ReadOptionalNumber(context, value, "d", 1.0, outMatrix.data[3]) &&
         ReadOptionalNumber(context, value, "e", 0.0, outMatrix.data[4]) &&
         ReadOptionalNumber(context, value, "f", 0.0, outMatrix.data[5]);
}

bool ReadSequenceLength(JSContext* context, JSValueConst array, std::uint32_t& length) {
  const JSValue lengthVal = JS_GetPropertyStr(context, array, "length");
  if (JS_IsException(lengthVal) || JS_ToUint32(context, &length, lengthVal) < 0) {
    JS_FreeValue(context, lengthVal);
    return false;
  }
  JS_FreeValue(context, lengthVal);
  if (length != 6 && length != 16) {
    JS_ThrowTypeError(context, "DOMMatrix sequence must contain 6 or 16 numbers");
    return false;
  }
  return true;
}

bool ReadMatrixSequence(JSContext* context, JSValueConst array, Transform2d& outMatrix) {
  std::uint32_t length = 0;
  if (!ReadSequenceLength(context, array, length)) {
    return false;
  }
  std::array<double, 16> values{};
  for (std::uint32_t i = 0; i < length; ++i) {
    const JSValue item = JS_GetPropertyUint32(context, array, i);
    if (JS_IsException(item) || JS_ToFloat64(context, &values[i], item) < 0) {
      JS_FreeValue(context, item);
      return false;
    }
    JS_FreeValue(context, item);
  }
  const std::array<std::size_t, 6> indices = length == 16
                                                 ? std::array<std::size_t, 6>{0, 1, 4, 5, 12, 13}
                                                 : std::array<std::size_t, 6>{0, 1, 2, 3, 4, 5};
  for (std::size_t i = 0; i < indices.size(); ++i) {
    outMatrix.data[i] = values[indices[i]];
  }
  return true;
}

Transform2d InvertMatrixOrNaN(const Transform2d& matrix) {
  const double a = matrix.data[0];
  const double b = matrix.data[1];
  const double c = matrix.data[2];
  const double d = matrix.data[3];
  const double e = matrix.data[4];
  const double f = matrix.data[5];
  const double det = a * d - b * c;
  Transform2d result;
  if (det == 0.0 || !std::isfinite(det)) {
    result.data[0] = result.data[1] = result.data[2] = result.data[3] = result.data[4] =
        result.data[5] = std::numeric_limits<double>::quiet_NaN();
    return result;
  }
  result.data[0] = d / det;
  result.data[1] = -b / det;
  result.data[2] = -c / det;
  result.data[3] = a / det;
  result.data[4] = (c * f - d * e) / det;
  result.data[5] = (b * e - a * f) / det;
  return result;
}

Transform2d MultiplyAffine(const Transform2d& lhs, const Transform2d& rhs) {
  Transform2d result;
  result.data[0] = lhs.data[0] * rhs.data[0] + lhs.data[2] * rhs.data[1];
  result.data[1] = lhs.data[1] * rhs.data[0] + lhs.data[3] * rhs.data[1];
  result.data[2] = lhs.data[0] * rhs.data[2] + lhs.data[2] * rhs.data[3];
  result.data[3] = lhs.data[1] * rhs.data[2] + lhs.data[3] * rhs.data[3];
  result.data[4] = lhs.data[0] * rhs.data[4] + lhs.data[2] * rhs.data[5] + lhs.data[4];
  result.data[5] = lhs.data[1] * rhs.data[4] + lhs.data[3] * rhs.data[5] + lhs.data[5];
  return result;
}

JSValue ConstructDomPoint(DomCall& call) {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double w = 1.0;
  if (!ReadOptionalNumberArg(call, 0, 0.0, x) || !ReadOptionalNumberArg(call, 1, 0.0, y) ||
      !ReadOptionalNumberArg(call, 2, 0.0, z) || !ReadOptionalNumberArg(call, 3, 1.0, w)) {
    return JS_EXCEPTION;
  }
  const JSValue object =
      NewConstructorInstance(call.context(), call.self(), GeometryInterface::DOMPoint);
  if (JS_IsException(object)) {
    return object;
  }
  if (!PopulatePointObject(call.context(), object, x, y, z, w)) {
    JS_FreeValue(call.context(), object);
    return JS_EXCEPTION;
  }
  return object;
}

JSValue PointFromPoint(DomCall& call) {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double w = 1.0;
  if (!ReadPointInit(call.context(), call.argument(0), x, y, z, w)) {
    return JS_EXCEPTION;
  }
  return MakeDomPoint(call.context(), x, y, z, w);
}

JSValue PointMatrixTransform(DomCall& call) {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double w = 1.0;
  Transform2d matrix;
  if (!RequireObjectReceiver(call.context(), call.self()) ||
      !ReadPointInit(call.context(), call.self(), x, y, z, w) ||
      !ReadMatrixInit(call.context(), call.argument(0), matrix)) {
    return JS_EXCEPTION;
  }
  return MakeDomPoint(call.context(), matrix.data[0] * x + matrix.data[2] * y + matrix.data[4] * w,
                      matrix.data[1] * x + matrix.data[3] * y + matrix.data[5] * w, z, w);
}

JSValue ConstructDomMatrix(DomCall& call) {
  Transform2d matrix;
  const JSValueConst init = call.argument(0);
  if (!JS_IsUndefined(init)) {
    if (!JS_IsArray(init)) {
      return JS_ThrowTypeError(call.context(),
                               "DOMMatrix constructor expects a sequence of 6 or 16 numbers");
    }
    if (!ReadMatrixSequence(call.context(), init, matrix)) {
      return JS_EXCEPTION;
    }
  }
  const JSValue object =
      NewConstructorInstance(call.context(), call.self(), GeometryInterface::DOMMatrix);
  if (JS_IsException(object)) {
    return object;
  }
  if (!PopulateMatrixObject(call.context(), object, matrix)) {
    JS_FreeValue(call.context(), object);
    return JS_EXCEPTION;
  }
  return object;
}

JSValue MatrixInverse(DomCall& call) {
  Transform2d matrix;
  if (!RequireObjectReceiver(call.context(), call.self()) ||
      !ReadMatrixInit(call.context(), call.self(), matrix)) {
    return JS_EXCEPTION;
  }
  return MakeDomMatrix(call.context(), InvertMatrixOrNaN(matrix));
}

JSValue MatrixMultiply(DomCall& call) {
  Transform2d lhs;
  Transform2d rhs;
  if (!RequireObjectReceiver(call.context(), call.self()) ||
      !ReadMatrixInit(call.context(), call.self(), lhs) ||
      !ReadMatrixInit(call.context(), call.argument(0), rhs)) {
    return JS_EXCEPTION;
  }
  return MakeDomMatrix(call.context(), MultiplyAffine(lhs, rhs));
}

JSValue MatrixTransformPoint(DomCall& call) {
  Transform2d matrix;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double w = 1.0;
  if (!RequireObjectReceiver(call.context(), call.self()) ||
      !ReadMatrixInit(call.context(), call.self(), matrix) ||
      !ReadPointInit(call.context(), call.argument(0), x, y, z, w)) {
    return JS_EXCEPTION;
  }
  return MakeDomPoint(call.context(), matrix.data[0] * x + matrix.data[2] * y + matrix.data[4] * w,
                      matrix.data[1] * x + matrix.data[3] * y + matrix.data[5] * w, z, w);
}

JSValue MatrixFromMatrix(DomCall& call) {
  Transform2d matrix;
  if (!ReadMatrixInit(call.context(), call.argument(0), matrix)) {
    return JS_EXCEPTION;
  }
  return MakeDomMatrix(call.context(), matrix);
}

constexpr std::array kPointMembers = {
    Method<&PointMatrixTransform, 0>("matrixTransform"),
};

constexpr std::array kMatrixMembers = {
    Method<&MatrixInverse, 0>("inverse"),
    Method<&MatrixMultiply, 0>("multiply"),
    Method<&MatrixTransformPoint, 0>("transformPoint"),
};

}  // namespace

JSValue GetCtm(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGGraphicsElement> graphics =
      element ? element->tryCast<svg::SVGGraphicsElement>() : std::nullopt;
  if (!graphics) {
    return element ? JS_ThrowTypeError(call.context(), "Illegal invocation") : JS_EXCEPTION;
  }
  const std::optional<Transform2d> matrix = graphics->getCTM();
  return matrix ? MakeDomMatrix(call.context(), *matrix) : JS_NULL;
}

JSValue GetScreenCtm(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGGraphicsElement> graphics =
      element ? element->tryCast<svg::SVGGraphicsElement>() : std::nullopt;
  if (!graphics) {
    return element ? JS_ThrowTypeError(call.context(), "Illegal invocation") : JS_EXCEPTION;
  }
  const std::optional<Transform2d> matrix = graphics->getScreenCTM();
  return matrix ? MakeDomMatrix(call.context(), *matrix) : JS_NULL;
}

namespace {

JSValue ConstructDomRect(DomCall& call) {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
  if (!ReadOptionalNumberArg(call, 0, 0.0, x) || !ReadOptionalNumberArg(call, 1, 0.0, y) ||
      !ReadOptionalNumberArg(call, 2, 0.0, width) || !ReadOptionalNumberArg(call, 3, 0.0, height)) {
    return JS_EXCEPTION;
  }
  const JSValue object =
      NewConstructorInstance(call.context(), call.self(), GeometryInterface::DOMRect);
  if (JS_IsException(object)) {
    return object;
  }
  if (!PopulateRectObject(call.context(), object, x, y, width, height)) {
    JS_FreeValue(call.context(), object);
    return JS_EXCEPTION;
  }
  return object;
}

JSValue RectFromRect(DomCall& call) {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
  if (!ReadRectInit(call.context(), call.argument(0), x, y, width, height)) {
    return JS_EXCEPTION;
  }
  return MakeDomRect(call.context(), x, y, width, height);
}

enum class RectEdge : std::uint8_t { Top, Right, Bottom, Left };

double MinEdge(double start, double end) {
  if (std::isnan(start) || std::isnan(end)) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (start == end) {
    return std::signbit(start) ? start : end;
  }
  return start < end ? start : end;
}

double MaxEdge(double start, double end) {
  if (std::isnan(start) || std::isnan(end)) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (start == end) {
    return std::signbit(start) ? end : start;
  }
  return start > end ? start : end;
}

template <RectEdge kEdge>
JSValue GetRectEdge(DomCall& call) {
  constexpr bool kVertical = kEdge == RectEdge::Top || kEdge == RectEdge::Bottom;
  constexpr bool kMin = kEdge == RectEdge::Top || kEdge == RectEdge::Left;
  double start = 0.0;
  double extent = 0.0;
  if (!RequireObjectReceiver(call.context(), call.self()) ||
      !ReadOptionalNumber(call.context(), call.self(), kVertical ? "y" : "x", 0.0, start) ||
      !ReadOptionalNumber(call.context(), call.self(), kVertical ? "height" : "width", 0.0,
                          extent)) {
    return JS_EXCEPTION;
  }
  const double end = start + extent;
  return JS_NewFloat64(call.context(), kMin ? MinEdge(start, end) : MaxEdge(start, end));
}

std::optional<svg::SVGGeometryElement> ThisGeometryElement(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGGeometryElement> geometry =
      element ? element->tryCast<svg::SVGGeometryElement>() : std::nullopt;
  if (!geometry && element) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return geometry;
}

template <bool kStroke>
JSValue IsPointInGeometry(DomCall& call) {
  const std::optional<svg::SVGGeometryElement> geometry = ThisGeometryElement(call);
  if (!geometry) {
    return JS_EXCEPTION;
  }
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double w = 1.0;
  if (!ReadPointInit(call.context(), call.argument(0), x, y, z, w)) {
    return JS_EXCEPTION;
  }
  const Vector2d point(x, y);
  return call.result(kStroke ? geometry->isPointInStroke(point) : geometry->isPointInFill(point));
}

constexpr std::array kRectMembers = {
    Property<&GetRectEdge<RectEdge::Bottom>>("bottom"),
    Property<&GetRectEdge<RectEdge::Left>>("left"),
    Property<&GetRectEdge<RectEdge::Right>>("right"),
    Property<&GetRectEdge<RectEdge::Top>>("top"),
};

}  // namespace

JSValue GetBBox(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGGraphicsElement> graphics =
      element ? element->tryCast<svg::SVGGraphicsElement>() : std::nullopt;
  if (!graphics) {
    return element ? JS_ThrowTypeError(call.context(), "Illegal invocation") : JS_EXCEPTION;
  }
  svg::SVGBoundingBoxOptions options;
  if (!ReadBoundingBoxOptions(call.context(), call.argument(0), options)) {
    return JS_EXCEPTION;
  }
  const Box2d box = graphics->getBBox(options);
  return MakeDomRect(call.context(), box.topLeft.x, box.topLeft.y, box.size().x, box.size().y);
}

JSValue GetTotalLength(DomCall& call) {
  const std::optional<svg::SVGGeometryElement> geometry = ThisGeometryElement(call);
  if (!geometry) {
    return JS_EXCEPTION;
  }
  return JS_NewFloat64(call.context(), geometry->computedPathLength());
}

JSValue GetPointAtLength(DomCall& call) {
  const std::optional<svg::SVGGeometryElement> geometry = ThisGeometryElement(call);
  if (!geometry) {
    return JS_EXCEPTION;
  }
  double distance = 0.0;
  if (JS_ToFloat64(call.context(), &distance, call.argument(0)) < 0) {
    return JS_EXCEPTION;
  }
  const Expected<Vector2d, DomError> point = geometry->getPointAtLength(distance);
  if (!point.has_value()) {
    return call.fail(point.error());
  }
  return MakeDomPoint(call.context(), point->x, point->y);
}

JSValue IsPointInFill(DomCall& call) {
  return IsPointInGeometry<false>(call);
}

JSValue IsPointInStroke(DomCall& call) {
  return IsPointInGeometry<true>(call);
}

namespace {

std::optional<svg::SVGSVGElement> ThisSvgElement(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGSVGElement> svg =
      element ? element->tryCast<svg::SVGSVGElement>() : std::nullopt;
  if (!svg && element) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return svg;
}

bool ReadRequiredRect(JSContext* context, JSValueConst value, Box2d& outRect) {
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "Argument is not a DOMRectInit object");
    return false;
  }
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
  if (!ReadRectInit(context, value, x, y, width, height)) {
    return false;
  }
  outRect = Box2d::FromXYWH(x, y, width, height);
  return true;
}

template <bool kEnclosure>
JSValue ListMatchingRect(DomCall& call) {
  const std::optional<svg::SVGSVGElement> svg = ThisSvgElement(call);
  Box2d rect;
  std::optional<svg::SVGElement> reference;
  if (!svg || !ReadRequiredRect(call.context(), call.argument(0), rect) ||
      !call.optionalElement(1, reference)) {
    return JS_EXCEPTION;
  }
  const std::vector<svg::SVGGraphicsElement> matches =
      kEnclosure ? svg->getEnclosureList(rect, reference)
                 : svg->getIntersectionList(rect, reference);
  std::vector<svg::SVGElement> elements;
  elements.reserve(matches.size());
  for (const svg::SVGGraphicsElement& match : matches) {
    elements.push_back(match);
  }
  return call.result(elements);
}

template <bool kEnclosure>
JSValue CheckMatchingRect(DomCall& call) {
  const std::optional<svg::SVGSVGElement> svg = ThisSvgElement(call);
  const std::optional<svg::SVGElement> target = svg ? call.element(0) : std::nullopt;
  Box2d rect;
  if (!target || !ReadRequiredRect(call.context(), call.argument(1), rect)) {
    return JS_EXCEPTION;
  }
  return call.result(kEnclosure ? svg->checkEnclosure(*target, rect)
                                : svg->checkIntersection(*target, rect));
}

constexpr std::size_t kMaxPathSegments = 128 * 1024;
constexpr std::size_t kMaxPathValues = 512 * 1024;

std::optional<svg::SVGPathElement> ThisPathElement(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  const std::optional<svg::SVGPathElement> path =
      element ? element->tryCast<svg::SVGPathElement>() : std::nullopt;
  if (!path && element) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return path;
}

std::optional<std::size_t> PathSegmentArity(char letter) {
  constexpr std::array<std::pair<std::string_view, std::size_t>, 5> kArities = {{
      {"Zz", 0},
      {"HhVv", 1},
      {"MmLlTt", 2},
      {"SsQq", 4},
      {"Cc", 6},
  }};
  if (letter == 'A' || letter == 'a') {
    return 7;
  }
  for (const auto& [letters, arity] : kArities) {
    if (letters.find(letter) != std::string_view::npos) {
      return arity;
    }
  }
  return std::nullopt;
}

bool ReadPathDataOptions(JSContext* context, JSValueConst value,
                         svg::SVGPathDataOptions& outOptions) {
  outOptions = svg::SVGPathDataOptions{};
  if (JS_IsUndefined(value) || JS_IsNull(value)) {
    return true;
  }
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "Argument is not an SVGPathDataSettings object");
    return false;
  }
  return ReadOptionalBool(context, value, "normalize", false, outOptions.normalize);
}

JSValue MakeSegmentObject(JSContext* context, const svg::SVGPathSegment& segment) {
  const JSValue object = JS_NewObject(context);
  if (JS_IsException(object)) {
    return object;
  }
  if (JS_DefinePropertyValueStr(context, object, "type", JS_NewStringLen(context, &segment.type, 1),
                                JS_PROP_C_W_E) < 0) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  const JSValue values = JS_NewArray(context);
  if (JS_IsException(values)) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  for (std::size_t i = 0; i < segment.values.size(); ++i) {
    if (JS_DefinePropertyValueUint32(context, values, static_cast<std::uint32_t>(i),
                                     JS_NewFloat64(context, segment.values[i]),
                                     JS_PROP_C_W_E) < 0) {
      JS_FreeValue(context, object);
      JS_FreeValue(context, values);
      return JS_EXCEPTION;
    }
  }
  if (JS_DefinePropertyValueStr(context, object, "values", values, JS_PROP_C_W_E) < 0) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return object;
}

bool ReadArrayLength(JSContext* context, JSValueConst value, const char* label,
                     std::uint32_t& outLength) {
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "%s is not a sequence", label);
    return false;
  }
  const JSValue lengthVal = JS_GetPropertyStr(context, value, "length");
  if (JS_IsException(lengthVal) || JS_ToUint32(context, &outLength, lengthVal) < 0) {
    JS_FreeValue(context, lengthVal);
    return false;
  }
  JS_FreeValue(context, lengthVal);
  return true;
}

bool ReadSegmentType(JSContext* context, JSValueConst entry, char& outType, std::size_t& outArity) {
  const JSValue typeVal = JS_GetPropertyStr(context, entry, "type");
  if (JS_IsException(typeVal)) {
    return false;
  }
  std::size_t length = 0;
  const char* const text = JS_ToCStringLen(context, &length, typeVal);
  JS_FreeValue(context, typeVal);
  if (text == nullptr) {
    return false;
  }
  const std::optional<std::size_t> arity = length == 1 ? PathSegmentArity(text[0]) : std::nullopt;
  const char ch = length == 1 ? text[0] : '\0';
  JS_FreeCString(context, text);
  if (!arity) {
    JS_ThrowTypeError(context, "Invalid SVG path segment type");
    return false;
  }
  outType = ch;
  outArity = *arity;
  return true;
}

bool ReadFiniteNumberAt(JSContext* context, JSValueConst array, std::uint32_t index,
                        double& outNumber) {
  const JSValue item = JS_GetPropertyUint32(context, array, index);
  const bool ok = !JS_IsException(item) && JS_ToFloat64(context, &outNumber, item) >= 0;
  JS_FreeValue(context, item);
  if (!ok) {
    return false;
  }
  if (!std::isfinite(outNumber)) {
    JS_ThrowTypeError(context, "SVG path segment value is not finite");
    return false;
  }
  return true;
}

void AppendFormattedSegmentNumber(std::string& outD, double number, bool isArcFlag) {
  outD.push_back(' ');
  if (isArcFlag) {
    outD.push_back(number != 0.0 ? '1' : '0');
  } else {
    outD += donner::detail::FormatNumberForSVG(number);
  }
}

bool AppendSegmentValues(JSContext* context, JSValueConst entry, char type, std::size_t arity,
                         std::string& outD) {
  const JSValue valuesVal = JS_GetPropertyStr(context, entry, "values");
  if (JS_IsException(valuesVal)) {
    return false;
  }
  std::uint32_t valueCount = 0;
  const bool lengthOk = ReadArrayLength(context, valuesVal, "Segment values", valueCount);
  if (!lengthOk || valueCount != arity) {
    JS_FreeValue(context, valuesVal);
    if (lengthOk) {
      JS_ThrowTypeError(context, "Invalid parameter count for SVG path segment");
    }
    return false;
  }
  const bool isArc = type == 'A' || type == 'a';
  for (std::uint32_t j = 0; j < valueCount; ++j) {
    double number = 0.0;
    if (!ReadFiniteNumberAt(context, valuesVal, j, number)) {
      JS_FreeValue(context, valuesVal);
      return false;
    }
    AppendFormattedSegmentNumber(outD, number, isArc && (j == 3 || j == 4));
  }
  JS_FreeValue(context, valuesVal);
  return true;
}

bool ReadPathDataSegment(DomCall& call, JSValueConst array, std::uint32_t index,
                         std::size_t& totalValues, std::string& outD) {
  const JSValue entry = JS_GetPropertyUint32(call.context(), array, index);
  if (JS_IsException(entry)) {
    return false;
  }
  if (!JS_IsObject(entry)) {
    JS_FreeValue(call.context(), entry);
    JS_ThrowTypeError(call.context(), "SVG path segment is not an object");
    return false;
  }
  char type = 0;
  std::size_t arity = 0;
  const bool okType = ReadSegmentType(call.context(), entry, type, arity);
  if (!okType || arity > kMaxPathValues - totalValues) {
    JS_FreeValue(call.context(), entry);
    if (okType) {
      JS_ThrowTypeError(call.context(), "SVG path segment value limit exceeded");
    }
    return false;
  }
  totalValues += arity;
  if (!outD.empty()) {
    outD.push_back(' ');
  }
  outD.push_back(type);
  const bool okValues = AppendSegmentValues(call.context(), entry, type, arity, outD);
  JS_FreeValue(call.context(), entry);
  return okValues;
}

}  // namespace

JSValue CreateSvgPoint(DomCall& call) {
  return ThisSvgElement(call) ? MakeDomPoint(call.context(), 0.0, 0.0) : JS_EXCEPTION;
}

JSValue CreateSvgRect(DomCall& call) {
  return ThisSvgElement(call) ? MakeDomRect(call.context(), 0.0, 0.0, 0.0, 0.0) : JS_EXCEPTION;
}

JSValue GetIntersectionList(DomCall& call) {
  return ListMatchingRect<false>(call);
}

JSValue GetEnclosureList(DomCall& call) {
  return ListMatchingRect<true>(call);
}

JSValue CheckIntersection(DomCall& call) {
  return CheckMatchingRect<false>(call);
}

JSValue CheckEnclosure(DomCall& call) {
  return CheckMatchingRect<true>(call);
}

JSValue GetPathData(DomCall& call) {
  const std::optional<svg::SVGPathElement> path = ThisPathElement(call);
  svg::SVGPathDataOptions options;
  if (!path || !ReadPathDataOptions(call.context(), call.argument(0), options)) {
    return JS_EXCEPTION;
  }
  const std::vector<svg::SVGPathSegment> segments = path->getPathData(options);
  const JSValue array = JS_NewArray(call.context());
  if (JS_IsException(array)) {
    return array;
  }
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i % 256 == 0 && !call.objects().engine().checkLimits()) {
      JS_FreeValue(call.context(), array);
      return DomCall::limitReached();
    }
    const JSValue item = MakeSegmentObject(call.context(), segments[i]);
    if (JS_IsException(item) ||
        JS_DefinePropertyValueUint32(call.context(), array, static_cast<std::uint32_t>(i), item,
                                     JS_PROP_C_W_E) < 0) {
      JS_FreeValue(call.context(), array);
      return JS_EXCEPTION;
    }
  }
  return array;
}

JSValue SetPathData(DomCall& call) {
  std::optional<svg::SVGPathElement> path = ThisPathElement(call);
  std::uint32_t count = 0;
  if (!path || !ReadArrayLength(call.context(), call.argument(0), "Path data", count)) {
    return JS_EXCEPTION;
  }
  if (count > kMaxPathSegments) {
    return JS_ThrowTypeError(call.context(), "SVG path segment limit exceeded");
  }
  const std::size_t writtenLimit = call.objects().engine().limits().writtenBytes;
  std::string serialized;
  std::size_t totalValues = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (i % 256 == 0 && !call.objects().engine().checkLimits()) {
      return DomCall::limitReached();
    }
    if (!ReadPathDataSegment(call, call.argument(0), i, totalValues, serialized)) {
      return JS_EXCEPTION;
    }
    if (serialized.size() > writtenLimit) {
      call.objects().engine().reachLimit(ScriptErrorType::WriteLimit);
      return DomCall::limitReached();
    }
  }
  if (!call.countWritten(serialized.size(), /*attributes=*/1)) {
    return DomCall::limitReached();
  }
  path->setD(RcString(serialized));
  return JS_UNDEFINED;
}

void AddGeometryFunctions(ClassBuilder& builder) {
  JSContext* const context = builder.context();
  DomObjects& objects = DomObjects::Of(context);
  const JSValue pointProto =
      builder.addClass("DOMPoint", JS_NULL, &DomCall::InvokeIndexed<&ConstructDomPoint>, 0);
  builder.addMembers(pointProto, kPointMembers);
  builder.addStaticMethod("DOMPoint", "fromPoint", &DomCall::Invoke<&PointFromPoint, 0>, 0);
  builder.addGlobalAlias("DOMPoint", "SVGPoint");
  objects.setGeometryPrototype(context, GeometryInterface::DOMPoint, pointProto);

  const JSValue matrixProto =
      builder.addClass("DOMMatrix", JS_NULL, &DomCall::InvokeIndexed<&ConstructDomMatrix>, 0);
  builder.addMembers(matrixProto, kMatrixMembers);
  builder.addStaticMethod("DOMMatrix", "fromMatrix", &DomCall::Invoke<&MatrixFromMatrix, 0>, 0);
  builder.addGlobalAlias("DOMMatrix", "SVGMatrix");
  objects.setGeometryPrototype(context, GeometryInterface::DOMMatrix, matrixProto);

  const JSValue rectProto =
      builder.addClass("DOMRect", JS_NULL, &DomCall::InvokeIndexed<&ConstructDomRect>, 0);
  builder.addMembers(rectProto, kRectMembers);
  builder.addStaticMethod("DOMRect", "fromRect", &DomCall::Invoke<&RectFromRect, 0>, 0);
  builder.addGlobalAlias("DOMRect", "SVGRect");
  objects.setGeometryPrototype(context, GeometryInterface::DOMRect, rectProto);
}

JSValue MakeDomPoint(JSContext* context, double x, double y, double z, double w) {
  const JSValueConst proto = DomObjects::Of(context).geometryPrototype(GeometryInterface::DOMPoint);
  const JSValue object = JS_NewObjectProto(context, proto);
  if (JS_IsException(object)) {
    return object;
  }
  if (!PopulatePointObject(context, object, x, y, z, w)) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return object;
}

JSValue MakeDomMatrix(JSContext* context, const Transform2d& matrix) {
  const JSValueConst proto =
      DomObjects::Of(context).geometryPrototype(GeometryInterface::DOMMatrix);
  const JSValue object = JS_NewObjectProto(context, proto);
  if (JS_IsException(object)) {
    return object;
  }
  if (!PopulateMatrixObject(context, object, matrix)) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return object;
}

bool ReadPointInit(JSContext* context, JSValueConst value, double& x, double& y, double& z,
                   double& w) {
  x = 0.0;
  y = 0.0;
  z = 0.0;
  w = 1.0;
  if (JS_IsUndefined(value) || JS_IsNull(value)) {
    return true;
  }
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "Argument is not a DOMPointInit object");
    return false;
  }
  return ReadOptionalNumber(context, value, "x", 0.0, x) &&
         ReadOptionalNumber(context, value, "y", 0.0, y) &&
         ReadOptionalNumber(context, value, "z", 0.0, z) &&
         ReadOptionalNumber(context, value, "w", 1.0, w);
}

JSValue MakeDomRect(JSContext* context, double x, double y, double width, double height) {
  const JSValueConst proto = DomObjects::Of(context).geometryPrototype(GeometryInterface::DOMRect);
  const JSValue object = JS_NewObjectProto(context, proto);
  if (JS_IsException(object)) {
    return object;
  }
  if (!PopulateRectObject(context, object, x, y, width, height)) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return object;
}

bool ReadRectInit(JSContext* context, JSValueConst value, double& x, double& y, double& width,
                  double& height) {
  x = 0.0;
  y = 0.0;
  width = 0.0;
  height = 0.0;
  if (JS_IsUndefined(value) || JS_IsNull(value)) {
    return true;
  }
  if (!JS_IsObject(value)) {
    JS_ThrowTypeError(context, "Argument is not a DOMRectInit object");
    return false;
  }
  return ReadOptionalNumber(context, value, "x", 0.0, x) &&
         ReadOptionalNumber(context, value, "y", 0.0, y) &&
         ReadOptionalNumber(context, value, "width", 0.0, width) &&
         ReadOptionalNumber(context, value, "height", 0.0, height);
}

}  // namespace donner::script
