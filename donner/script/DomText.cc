#include "donner/script/DomText.h"

#include <cstddef>
#include <cstdint>
#include <optional>

#include "donner/base/Box.h"
#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/Vector2.h"
#include "donner/script/DomGeometry.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGTextContentElement.h"

namespace donner::script {

namespace {

using svg::SVGTextContentElement;

/// Get the text content element that the function was called on. If it is not one, throws and
/// returns nothing.
std::optional<SVGTextContentElement> ThisText(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisElement();
  if (!element) {
    return std::nullopt;
  }
  // SPEC: In the IDL of SVG 2, `SVGAElement` inherits from `SVGGraphicsElement`. In C++, an `<a>`
  // is text content too.
  std::optional<SVGTextContentElement> text = element->type() == svg::ElementType::A
                                                  ? std::nullopt
                                                  : element->tryCast<SVGTextContentElement>();
  if (!text) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return text;
}

/// Convert an argument to an `unsigned long`. If that fails, throws and returns nothing.
std::optional<std::size_t> IndexArgument(DomCall& call, std::size_t index) {
  std::uint32_t value = 0;
  if (JS_ToUint32(call.context(), &value, call.argument(index)) < 0) {
    return std::nullopt;
  }
  return value;
}

JSValue ToScript(JSContext* context, double number) {
  return JS_NewFloat64(context, number);
}

JSValue ToScript(JSContext* context, const Vector2d& point) {
  return MakeDomPoint(context, point.x, point.y);
}

JSValue ToScript(JSContext* context, const Box2d& box) {
  return MakeDomRect(context, box.topLeft.x, box.topLeft.y, box.width(), box.height());
}

template <typename T>
JSValue ResultOf(DomCall& call, const Expected<T, DomError>& value) {
  return value.has_value() ? ToScript(call.context(), *value) : call.fail(value.error());
}

/// Call the function \p kGetter of the text with the index of a character.
template <auto kGetter>
JSValue GetFromCharacter(DomCall& call) {
  const std::optional<SVGTextContentElement> text = ThisText(call);
  const std::optional<std::size_t> character = text ? IndexArgument(call, 0) : std::nullopt;
  return character ? ResultOf(call, ((*text).*kGetter)(*character)) : JS_EXCEPTION;
}

}  // namespace

JSValue GetNumberOfChars(DomCall& call) {
  const std::optional<SVGTextContentElement> text = ThisText(call);
  return text ? JS_NewInt64(call.context(), text->getNumberOfChars()) : JS_EXCEPTION;
}

JSValue GetComputedTextLength(DomCall& call) {
  const std::optional<SVGTextContentElement> text = ThisText(call);
  return text ? JS_NewFloat64(call.context(), text->getComputedTextLength()) : JS_EXCEPTION;
}

JSValue GetSubStringLength(DomCall& call) {
  const std::optional<SVGTextContentElement> text = ThisText(call);
  const std::optional<std::size_t> start = text ? IndexArgument(call, 0) : std::nullopt;
  const std::optional<std::size_t> count = start ? IndexArgument(call, 1) : std::nullopt;
  return count ? ResultOf(call, text->getSubStringLength(*start, *count)) : JS_EXCEPTION;
}

JSValue GetStartPositionOfChar(DomCall& call) {
  return GetFromCharacter<&SVGTextContentElement::getStartPositionOfChar>(call);
}

JSValue GetEndPositionOfChar(DomCall& call) {
  return GetFromCharacter<&SVGTextContentElement::getEndPositionOfChar>(call);
}

JSValue GetExtentOfChar(DomCall& call) {
  return GetFromCharacter<&SVGTextContentElement::getExtentOfChar>(call);
}

JSValue GetRotationOfChar(DomCall& call) {
  return GetFromCharacter<&SVGTextContentElement::getRotationOfChar>(call);
}

JSValue GetCharNumAtPosition(DomCall& call) {
  const std::optional<SVGTextContentElement> text = ThisText(call);
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double w = 1.0;
  if (!text || !ReadPointInit(call.context(), call.argument(0), x, y, z, w)) {
    return JS_EXCEPTION;
  }
  return JS_NewInt64(call.context(), text->getCharNumAtPosition(Vector2d(x, y)));
}

}  // namespace donner::script
