#include <limits>

#include "donner/svg/components/animation/AnimationFilterValues.h"

namespace donner::svg::components {

bool IsFilterPrimitive(const Registry& /*registry*/, Entity /*target*/) {
  return false;
}

std::optional<std::string> FilterRegionBaseValue(Registry& /*registry*/, Entity /*target*/,
                                                 std::string_view /*name*/,
                                                 AnimationResourceBudget& /*budget*/,
                                                 InheritanceReferenceReader /*readReference*/) {
  return std::nullopt;
}

std::optional<std::string> FilterAttributeBaseValue(Registry& /*registry*/, Entity /*target*/,
                                                    std::string_view /*name*/,
                                                    AnimationResourceBudget& /*budget*/) {
  return std::nullopt;
}

std::optional<bool> FilterUsesBoundingBoxUnits(Registry& /*registry*/, Entity /*target*/,
                                               AnimationResourceBudget& /*budget*/,
                                               InheritanceReferenceReader /*readReference*/) {
  return std::nullopt;
}

bool HasFilterNumber(Registry& /*registry*/, Entity /*target*/, std::string_view /*name*/) {
  return false;
}

std::size_t FilterListCapacity(const Registry& /*registry*/, Entity /*target*/,
                               std::string_view /*name*/) {
  return 0;
}

int MaximumFilterOrder() {
  return std::numeric_limits<int>::max();
}

std::optional<RcString> FilterReferenceValue(const Registry& /*registry*/, Entity /*target*/) {
  return std::nullopt;
}

}  // namespace donner::svg::components
