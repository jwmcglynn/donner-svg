#include "donner/base/FormatNumber.h"

#include <cmath>
#include <cstdint>
#include <format>

namespace donner::detail {

std::string FormatNumberForSVG(double value) {
  // INVARIANT: The upper bound is exclusive, because INT64_MAX converts to the double 2^63.
  // Accepting 2^63 would make the cast to int64_t undefined.
  constexpr double kMinimumInteger = -0x1p63;
  constexpr double kIntegerUpperBound = 0x1p63;
  if (value == std::trunc(value) && std::isfinite(value) && value >= kMinimumInteger &&
      value < kIntegerUpperBound) {
    return std::format("{}", static_cast<std::int64_t>(value));
  }
  return std::format("{}", value);
}

}  // namespace donner::detail
