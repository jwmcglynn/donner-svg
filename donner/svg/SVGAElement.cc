#include "donner/svg/SVGAElement.h"

#include "donner/svg/components/HyperlinkComponent.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"

namespace donner::svg {

SVGAElement SVGAElement::CreateOn(EntityHandle handle) {
  CreateEntityOn(handle, Tag, Type);

  // INVARIANT: Do not set NoTraverseChildren here, as `<tspan>` does. Outside of text, `<a>` groups
  // arbitrary graphics like `<g>`, so its children must be rendered. Inside text, the text layout
  // handles it and the renderer never reaches it.
  return SVGAElement(handle);
}

void SVGAElement::setHref(const std::optional<RcString>& value) {
  if (value) {
    setHrefAttribute(std::string_view(*value));
  } else {
    setHrefAttribute(std::nullopt);
  }
}

std::optional<RcString> SVGAElement::href() const {
  if (const auto* component = handle_.try_get<components::HyperlinkComponent>()) {
    if (!component->href.empty()) {
      return component->href;
    }
  }

  return std::nullopt;
}

void SVGAElement::setTarget(const std::optional<RcStringOrRef>& value) {
  if (value) {
    (void)setAttribute("target", *value);
  } else {
    removeAttribute("target");
  }
}

std::optional<RcString> SVGAElement::target() const {
  std::optional<RcString> value = getAttribute("target");
  return value && !value->empty() ? value : std::nullopt;
}

}  // namespace donner::svg
