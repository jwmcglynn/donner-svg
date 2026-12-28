#include "donner/svg/renderer/AnimationFilterAttributes.h"

namespace donner::svg::components {

bool ApplyFilterRegionLength(Registry& /*registry*/, Entity /*entity*/, std::string_view /*name*/,
                             Lengthd /*value*/) {
  return false;
}

bool ApplyFilterUnits(Registry& /*registry*/, Entity /*entity*/, std::string_view /*name*/,
                      bool /*userSpace*/) {
  return false;
}

bool ApplyFilterPrimitiveAttribute(Registry& /*registry*/, Entity /*entity*/,
                                   std::string_view /*name*/, std::string_view /*value*/) {
  return false;
}

void ApplyFilterReference(Registry& /*registry*/, Entity /*entity*/,
                          const std::optional<RcString>& /*value*/) {}

void ClearFilterAnimation(Registry& /*registry*/) {}

bool RemoveFilterAnimation(Registry& /*registry*/, Entity /*entity*/) {
  return false;
}

}  // namespace donner::svg::components
