#include "donner/svg/components/paint/GradientComponent.h"

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"

namespace donner::svg::components {

void ComputedGradientComponent::inheritAttributesFrom(EntityHandle handle, EntityHandle base) {
  if (base) {
    if (auto* computedBase = base.try_get<ComputedGradientComponent>()) {
      gradientUnits = computedBase->gradientUnits;
      spreadMethod = computedBase->spreadMethod;
    }
  }

  // SPEC: SVG 2, section 14.1.1 (Using paint servers as templates): the attributes of the template
  // apply only where this element does not specify them. These two are shared, so a linear gradient
  // can take them from a radial gradient and the other way round.
  const GradientComponent gradient =
      PresentedGradientComponent(*handle.registry(), handle.entity());
  if (gradient.gradientUnits) {
    gradientUnits = gradient.gradientUnits.value();
  }
  if (gradient.spreadMethod) {
    spreadMethod = gradient.spreadMethod.value();
  }

  if (auto* linearGradient = handle.try_get<LinearGradientComponent>()) {
    linearGradient->inheritAttributes(handle, base);
  }

  if (auto* radialGradient = handle.try_get<RadialGradientComponent>()) {
    radialGradient->inheritAttributes(handle, base);
  }
}

}  // namespace donner::svg::components
