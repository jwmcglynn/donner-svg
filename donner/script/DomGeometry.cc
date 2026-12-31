#include "donner/script/DomGeometry.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/svg/SVGGraphicsElement.h"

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

}  // namespace donner::script
