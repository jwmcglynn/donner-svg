#include "donner/svg/SVGFEImageElement.h"

#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/FilterAttributes.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"

namespace donner::svg {

SVGFEImageElement SVGFEImageElement::CreateOn(EntityHandle handle) {
  CreateEntityOn(handle, Tag, Type);
  handle.emplace<components::FEImageComponent>();
  handle.emplace<components::ImageComponent>();
  return SVGFEImageElement(handle);
}

RcString SVGFEImageElement::href() const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  std::optional<RcString> value = getAttribute("href");
  if (!value) {
    if (const auto* attributes = handle_.try_get<donner::components::AttributesComponent>()) {
      value = xml::components::FindXLinkAttribute(*handle_.registry(), handle_.entity(),
                                                  *attributes, "href");
    }
  }
  return value.value_or(RcString());
}

void SVGFEImageElement::setHref(const RcStringOrRef& value) {
  (void)setAttribute("href", value);
}

PreserveAspectRatio SVGFEImageElement::preserveAspectRatio() const {
  return details::ParseAuthoredAttribute<components::FEImageComponent>(*this, "preserveAspectRatio")
      .preserveAspectRatio;
}

void SVGFEImageElement::setPreserveAspectRatio(const PreserveAspectRatio& value) {
  (void)setAttribute("preserveAspectRatio", value.toAttributeValue());
}

}  // namespace donner::svg
