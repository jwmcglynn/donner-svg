#include "donner/svg/internal/TransientTransform.h"

#include <optional>
#include <string_view>
#include <tuple>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/css/Specificity.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/renderer/AnimationPresentation.h"
#include "donner/svg/renderer/ExternalUseStyleRetention.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg::internal {

void SetTransientElementTransform(const SVGElement& element, const Transform2d& parentFromEntity) {
  element.withWriteAccess([&parentFromEntity](DocumentWriteAccess& access, EntityHandle handle) {
    components::LayoutSystem().setRawEntityFromParentTransform(handle, parentFromEntity);
    access.bumpMutationRevision();
  });
}

void ClearTransientElementTransform(const SVGElement& element) {
  // Read before acquiring write access: ConcurrentDom uses a non-recursive lock.
  const std::optional<RcString> authored = element.getAttribute("transform");
  element.withWriteAccess([&authored](DocumentWriteAccess& access, EntityHandle handle) {
    auto* component = handle.try_get<components::TransformComponent>();
    if (!component || component->transform.specificity != css::Specificity::Override()) {
      return;
    }
    component->transform.clear();
    if (authored.has_value()) {
      std::ignore = handle.get_or_emplace<components::StyleComponent>().trySetPresentationAttribute(
          handle, "transform", *authored);
    }
    components::LayoutSystem().invalidate(handle);
    access.bumpMutationRevision();
  });
}

void RestoreUnanimatedTransform(const SVGElement& element) {
  element.withWriteAccess([](DocumentWriteAccess&, EntityHandle handle) {
    components::RestoreAnimationPresentationForMutation(*handle.registry(), handle.entity());
  });
}

CssCascade ClassifyCssCascadedProperty(const SVGElement& element, std::string_view name) {
  return element.withWriteAccess([name](DocumentWriteAccess&, EntityHandle handle) {
    components::ExternalUseStyleRetention::RestoreStandaloneForRead(*handle.registry());
    components::StyleSystem::preparePendingStylesForPublicQuery(*handle.registry());
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    const components::ComputedStyleComponent& style =
        components::StyleSystem().computeStyle(handle, disabledSink);
    if (!style.properties()) {
      return CssCascade::None;
    }
    const auto& properties = style.properties()->unparsedProperties;
    const auto it = properties.find(RcString(name));
    if (it == properties.end() || it->second.variableFromPresentation) {
      return CssCascade::None;
    }
    const css::Specificity::SpecialType special = it->second.specificity.specialValue();
    const bool important = it->second.declaration.important ||
                           special == css::Specificity::SpecialType::Important ||
                           special == css::Specificity::SpecialType::ImportantStyleAttribute;
    return important ? CssCascade::Important : CssCascade::Normal;
  });
}

CssCascade ClassifyCssCascadedTransform(const SVGElement& element) {
  return ClassifyCssCascadedProperty(element, "transform");
}

bool HasCssCascadedTransform(const SVGElement& element) {
  return ClassifyCssCascadedTransform(element) != CssCascade::None;
}

}  // namespace donner::svg::internal
