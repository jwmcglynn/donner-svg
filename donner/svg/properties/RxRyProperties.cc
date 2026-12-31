#include "donner/svg/properties/RxRyProperties.h"

namespace donner::svg {

std::tuple<Lengthd, double> CalculateRadiusMaybeAuto(const Property<Lengthd>& property,
                                                     const Property<Lengthd>& fallbackProperty,
                                                     const Box2d& viewBox,
                                                     const FontMetrics& fontMetrics,
                                                     Lengthd::Extent propertyExtent,
                                                     Lengthd::Extent fallbackExtent) {
  if (const auto value = property.get()) {
    const double pixels = value->toPixels(viewBox, fontMetrics, propertyExtent);

    if (pixels >= 0.0) {
      return std::make_tuple(*value, pixels);
    }
  }

  // SPEC: SVG 2, sections 7.4 (The rx property) and 7.5 (The ry property): an auto or negative
  // radius takes the value of the other radius, or 0 if that one is also auto or negative.
  if (const auto fallbackValue = fallbackProperty.get()) {
    const double fallbackPixels = fallbackValue->toPixels(viewBox, fontMetrics, fallbackExtent);
    if (fallbackPixels >= 0.0) {
      return std::make_tuple(*fallbackValue, fallbackPixels);
    }
  }

  return std::make_tuple(Lengthd(0, Lengthd::Unit::None), 0.0);
}

}  // namespace donner::svg
