#include "donner/script/DomLinks.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/RcString.h"
#include "donner/base/parser/Url.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomUrlParts.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGElement.h"

namespace donner::script {

namespace {

using svg::SVGElement;
using xml::XMLQualifiedName;

constexpr char kHrefLang[] = "hreflang";
constexpr char kRel[] = "rel";
constexpr char kType[] = "type";

/// Get the `a` element that the function was called on. If there is none, throws and returns
/// nothing.
std::optional<SVGElement> ThisLink(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  if (element && element->type() != svg::ElementType::A) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
    return std::nullopt;
  }
  return element;
}

/// Get the attribute \p kName, or an empty string if there is none.
// SPEC: https://html.spec.whatwg.org/#reflecting-content-attributes-in-idl-attributes
template <const char* kName>
JSValue GetReflected(DomCall& call) {
  const std::optional<SVGElement> element = ThisLink(call);
  return element ? call.result(std::string_view(element->getAttribute(kName).value_or(RcString())))
                 : JS_EXCEPTION;
}

template <const char* kName>
JSValue SetReflected(DomCall& call) {
  std::optional<SVGElement> element = ThisLink(call);
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(*element, kName, *value) : JS_EXCEPTION;
}

/// The URL of a link.
class LinkUrl {
public:
  explicit LinkUrl(const SVGElement& element) : element_(element) {}

  static std::optional<LinkUrl> Of(DomCall& call) {
    const std::optional<SVGElement> element = ThisLink(call);
    return element ? std::make_optional<LinkUrl>(*element) : std::nullopt;
  }

  // SPEC: https://svgwg.org/svg2-draft/linking.html#InterfaceSVGAElement, "set the url". A document
  // without a URL has the URL `about:blank`, see https://dom.spec.whatwg.org/#concept-document-url.
  std::optional<parser::Url> read(DomCall& call) const {
    const std::optional<RcString> href = element_.getAttribute(attributeName(call));
    if (!href) {
      return std::nullopt;
    }
    std::optional<parser::Url> base = parser::Url::Parse(call.document().documentUrl());
    if (!base) {
      base = parser::Url::Parse("about:blank");
    }
    return parser::Url::Parse(*href, &base.value());
  }

  JSValue write(DomCall& call, const parser::Url& url) {
    return call.writeAttribute(element_, attributeName(call), url.href());
  }

private:
  /// Get the name of the attribute with the URL. A prefix for XLink can have any name.
  XMLQualifiedName attributeName(DomCall& call) const {
    XMLQualifiedName href("href");
    return element_.hasAttribute(href)
               ? href
               : call.findAttribute(element_, "http://www.w3.org/1999/xlink", "href")
                     .value_or(href);
  }

  SVGElement element_;
};

JSValue GetRelList(DomCall& call) {
  return ThisLink(call) ? call.objects().view(call.context(), call.self(), ElementView::RelList)
                        : JS_EXCEPTION;
}

constexpr std::array kLinkMembers = {
    WritableProperty<&GetReflected<kHrefLang>, &SetReflected<kHrefLang>>("hreflang"),
    WritableProperty<&GetReflected<kRel>, &SetReflected<kRel>>("rel"),
    WritableProperty<&GetReflected<kType>, &SetReflected<kType>>("type"),
    // SPEC: https://svgwg.org/svg2-draft/linking.html#InterfaceSVGAElement: `relList` has
    // `[PutForwards=value]`, so setting it sets `rel`.
    WritableProperty<&GetRelList, &SetReflected<kRel>>("relList"),
};

}  // namespace

void AddLinkFunctions(ClassBuilder& builder, JSValueConst svgElement) {
  const JSValue link = builder.addClass("SVGAElement", svgElement);
  builder.addMembers(link, kLinkMembers);
  builder.addMembers(link, kUrlPartMembers<LinkUrl>);
  DomObjects::Of(builder.context()).setLinkPrototype(link);
}

}  // namespace donner::script
