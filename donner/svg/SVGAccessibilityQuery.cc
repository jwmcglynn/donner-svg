#include "donner/svg/SVGAccessibilityQuery.h"

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/accessibility/AccessibilitySystem.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg {

AccessibilityTree ComputeAccessibilityTree(const SVGDocument& document) {
  const auto access = document.writeAccess();
  Registry& registry = access.registry();
  ParseWarningSink warningSink = ParseWarningSink::Disabled();
  components::RenderingContext(registry).instantiateRenderTree(/*verbose=*/false, warningSink);
  const components::StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry);
  return components::AccessibilitySystem().createTree(registry);
}

}  // namespace donner::svg
