#include "donner/script/DomAnimatedValues.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "donner/base/FormatNumber.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/script/DomLengths.h"
#include "donner/script/DomLists.h"
#include "donner/svg/SVGGeometryElement.h"
#include "donner/svg/parser/ViewBoxParser.h"

namespace donner::script {

namespace {

using svg::SVGElement;
using xml::XMLQualifiedName;

/// Get the name of the attribute that an `SVGAnimatedString` shows for \p element.
XMLQualifiedName ShownAttribute(DomCall& call, const SVGElement& element,
                                StringAttribute attribute) {
  switch (attribute) {
    case StringAttribute::Class: return XMLQualifiedName("class");
    case StringAttribute::Target: return XMLQualifiedName("target");
    case StringAttribute::Href: break;
  }
  // SPEC: SVG 2, section 4.6.7: `baseVal` uses the deprecated `xlink:href` if there is no `href`.
  return call.hrefAttribute(element);
}

/// Get the attribute that the `SVGAnimatedString` of this call shows.
StringAttribute ThisStringAttribute(const DomCall& call) {
  return static_cast<StringAttribute>(
      call.objects().viewAttribute(call.self(), ElementView::AnimatedString));
}

JSValue GetString(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::AnimatedString);
  if (!element) {
    return JS_EXCEPTION;
  }
  const StringAttribute attribute = ThisStringAttribute(call);
  const std::optional<RcString> value =
      element->getAttribute(ShownAttribute(call, *element, attribute));
  // SPEC: SVG 2, section 16.2: the initial value of `target` is `_self`.
  return call.result(value ? std::string_view(*value)
                           : std::string_view(attribute == StringAttribute::Target ? "_self" : ""));
}

JSValue SetString(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::AnimatedString);
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(
                     *element, ShownAttribute(call, *element, ThisStringAttribute(call)), *value)
               : JS_EXCEPTION;
}

JSValue GetNumber(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::AnimatedNumber);
  if (!element) {
    return JS_EXCEPTION;
  }
  const auto geometry = element->tryCast<svg::SVGGeometryElement>();
  return JS_NewFloat64(call.context(), geometry ? geometry->pathLength().value_or(0.0) : 0.0);
}

JSValue SetNumber(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::AnimatedNumber);
  const std::optional<double> value = element ? call.number(0) : std::nullopt;
  return value ? call.writeAttribute(*element, "pathLength", detail::FormatNumberForSVG(*value))
               : JS_EXCEPTION;
}

/// The numbers of a `viewBox`: x, y, width and height.
using RectNumbers = std::array<double, 4>;

/// Get the `viewBox` of \p element, or zeros if it is missing or invalid.
RectNumbers ViewBoxOf(const SVGElement& element) {
  const ParseResult<RectNumbers> numbers = svg::parser::ViewBoxParser::ParseNumbers(
      element.getAttribute("viewBox").value_or(RcString()));
  return numbers.hasResult() ? numbers.result() : RectNumbers{};
}

/// Getter of one of the two rectangles of a `viewBox`.
template <std::size_t kIndex>
JSValue GetRect(DomCall& call) {
  return GetPartOfView(call, ElementView::AnimatedRect, ElementView::Rect,
                       [](std::size_t) { return kIndex; });
}

template <std::size_t kIndex>
JSValue GetRectNumber(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Rect);
  return element ? JS_NewFloat64(call.context(), ViewBoxOf(*element)[kIndex]) : JS_EXCEPTION;
}

template <std::size_t kIndex>
JSValue SetRectNumber(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::Rect);
  const std::optional<double> value = element ? call.number(0) : std::nullopt;
  if (!value) {
    return JS_EXCEPTION;
  }
  RectNumbers numbers = ViewBoxOf(*element);
  numbers[kIndex] = *value;
  std::string text;
  for (const double number : numbers) {
    text += (text.empty() ? "" : " ") + detail::FormatNumberForSVG(number);
  }
  return call.writeAttribute(*element, "viewBox", text);
}

constexpr std::array kAnimatedNumberMembers = {
    Property<&GetNumber>("animVal"),
    WritableProperty<&GetNumber, &SetNumber>("baseVal"),
};

constexpr std::array kAnimatedRectMembers = {
    Property<&GetRect<1>>("animVal"),
    Property<&GetRect<0>>("baseVal"),
};

// SPEC: SVG 2, section 4.6.8: a change of `baseVal` or `animVal` writes the attribute.
constexpr std::array kRectMembers = {
    WritableProperty<&GetRectNumber<0>, &SetRectNumber<0>>("x"),
    WritableProperty<&GetRectNumber<1>, &SetRectNumber<1>>("y"),
    WritableProperty<&GetRectNumber<2>, &SetRectNumber<2>>("width"),
    WritableProperty<&GetRectNumber<3>, &SetRectNumber<3>>("height"),
};

/// Create the class of a view.
void AddViewClass(ClassBuilder& builder, ElementView view, const char* name,
                  std::span<const Member> members) {
  const JSValue prototype = builder.addClass(name, JS_NULL);
  builder.addMembers(prototype, members);
  DomObjects::Of(builder.context()).setViewPrototype(builder.context(), view, prototype);
}

bool InitRectView(JSContext* context, JSValueConst object) {
  ClassBuilder builder(context);
  builder.addMembers(object, kRectMembers);
  return builder.succeeded();
}

constexpr std::array kAnimatedStringMembers = {
    // SPEC: SVG 2, section 4.6.7: `animVal` shows the same value as `baseVal`.
    Property<&GetString>("animVal"),
    WritableProperty<&GetString, &SetString>("baseVal"),
};

}  // namespace

JSValue GetAttributeObject(DomCall& call, ElementView view, std::size_t attribute) {
  return call.thisElement() ? call.objects().view(call.context(), call.self(), view, attribute)
                            : JS_EXCEPTION;
}

JSValue GetPartOfView(DomCall& call, ElementView view, ElementView part,
                      std::size_t (*partOf)(std::size_t)) {
  const std::optional<SVGElement> element = call.thisView(view);
  if (!element) {
    return JS_EXCEPTION;
  }
  DomObjects& objects = call.objects();
  const JSValue elementObject = objects.wrap(call.context(), *element);
  if (JS_IsException(elementObject)) {
    return elementObject;
  }
  const JSValue result = objects.view(call.context(), elementObject, part,
                                      partOf(objects.viewAttribute(call.self(), view)));
  JS_FreeValue(call.context(), elementObject);
  return result;
}

JSValue GetPathLength(DomCall& call) {
  return GetAttributeObject(call, ElementView::AnimatedNumber, 0);
}

JSValue GetViewBox(DomCall& call) {
  return GetAttributeObject(call, ElementView::AnimatedRect, 0);
}

void AddAnimatedValueClasses(ClassBuilder& builder) {
  AddViewClass(builder, ElementView::AnimatedString, "SVGAnimatedString", kAnimatedStringMembers);
  AddViewClass(builder, ElementView::AnimatedNumber, "SVGAnimatedNumber", kAnimatedNumberMembers);
  AddViewClass(builder, ElementView::AnimatedRect, "SVGAnimatedRect", kAnimatedRectMembers);
  DomObjects& objects = DomObjects::Of(builder.context());
  objects.setViewPrototype(
      builder.context(), ElementView::Rect,
      JS_DupValue(builder.context(), objects.geometryPrototype(GeometryInterface::DOMRect)));
  objects.setViewInitializer(ElementView::Rect, &InitRectView);
  AddLengthClasses(builder);
  AddListClasses(builder);
}

}  // namespace donner::script
