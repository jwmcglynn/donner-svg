#include "donner/base/Utils.h"
#include "donner/svg/FilterElements.h"

namespace donner::svg::details {

ElementCreator FindFilterElementCreator(ElementType /*type*/) {
  return nullptr;
}

std::optional<ParseDiagnostic> ApplyFilterElementAttribute(AttributeParseContext& /*context*/,
                                                           SVGElement& /*element*/,
                                                           const xml::XMLQualifiedNameRef& /*name*/,
                                                           std::string_view /*value*/) {
  UTILS_UNREACHABLE();
}

void CopyFilterElementState(EntityHandle /*source*/, EntityHandle /*target*/) {}

bool IsSeparatedFilterAttribute(EntityHandle /*handle*/, std::string_view /*name*/) {
  return false;
}

bool ReconcileFilterElementHref(EntityHandle /*handle*/, const std::optional<RcString>& /*href*/) {
  return false;
}

bool ResetRemovedFilterAttribute(EntityHandle /*handle*/,
                                 const xml::XMLQualifiedNameRef& /*name*/) {
  return false;
}

}  // namespace donner::svg::details
