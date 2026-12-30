#include "donner/script/DomAnimatedValues.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/script/DomLengths.h"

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
  const XMLQualifiedName href("href");
  if (element.hasAttribute(href)) {
    return href;
  }
  return call.findAttribute(element, "http://www.w3.org/1999/xlink", "href").value_or(href);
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
  const std::optional<RcString> value =
      element->getAttribute(ShownAttribute(call, *element, ThisStringAttribute(call)));
  return call.result(std::string_view(value.value_or(RcString())));
}

JSValue SetString(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::AnimatedString);
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(
                     *element, ShownAttribute(call, *element, ThisStringAttribute(call)), *value)
               : JS_EXCEPTION;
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

void AddAnimatedValueClasses(ClassBuilder& builder) {
  DomObjects& objects = DomObjects::Of(builder.context());
  const JSValue animatedString = builder.addClass("SVGAnimatedString", JS_NULL);
  builder.addMembers(animatedString, kAnimatedStringMembers);
  objects.setViewPrototype(builder.context(), ElementView::AnimatedString, animatedString);
  AddLengthClasses(builder);
}

}  // namespace donner::script
