#include "donner/svg/SVGScriptElement.h"

#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"

namespace donner::svg {

SVGScriptElement SVGScriptElement::CreateOn(EntityHandle handle) {
  CreateEntityOn(handle, Tag, Type);
  handle.emplace<components::RenderingBehaviorComponent>(
      components::RenderingBehavior::Nonrenderable);
  return SVGScriptElement(handle);
}

RcString SVGScriptElement::scriptType() const {
  return getAttribute("type").value_or(RcString());
}

void SVGScriptElement::setType(const RcStringOrRef& type) {
  (void)setAttribute("type", type);
}

std::optional<RcString> SVGScriptElement::href() const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  if (std::optional<RcString> value = getAttribute("href")) {
    return value;
  }
  if (const auto* attributes = handle_.try_get<donner::components::AttributesComponent>()) {
    for (const xml::XMLQualifiedNameRef& name : attributes->attributes()) {
      if (xml::components::IsXLinkAttribute(*handle_.registry(), handle_.entity(), name, "href")) {
        return attributes->getAttribute(name);
      }
    }
  }
  return std::nullopt;
}

void SVGScriptElement::setHref(const std::optional<RcString>& value) {
  if (value) {
    setHrefAttribute(std::string_view(*value));
  } else {
    setHrefAttribute(std::nullopt);
  }
}

}  // namespace donner::svg
