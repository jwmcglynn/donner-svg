#include "donner/svg/renderer/RenderedElements.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/MatchedPropertiesCache.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/core/Display.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/ScopedContextSwap.h"

namespace donner::svg::components {

namespace {

using donner::components::TreeComponent;

ElementType TypeOf(const Registry& registry, Entity element) {
  const auto* type = registry.try_get<ElementTypeComponent>(element);
  return type ? type->type() : ElementType::Unknown;
}

RenderingBehavior BehaviorOf(const Registry& registry, Entity element) {
  const auto* behavior = registry.try_get<RenderingBehaviorComponent>(element);
  return behavior ? behavior->behavior : RenderingBehavior::Default;
}

/// Get the elements from the root to \p element, or nothing if it is not in the document.
std::vector<Entity> PathFromRoot(const Registry& registry, Entity root, Entity element) {
  std::vector<Entity> path;
  for (Entity current = element; current != entt::null;
       current = registry.get<TreeComponent>(current).parent()) {
    path.push_back(current);
    if (current == root) {
      std::ranges::reverse(path);
      return path;
    }
  }
  return {};
}

/// Whether an element that is rendered renders a child, apart from the styles of the child.
/// \p inText says whether the element is a `<text>` or content of one.
bool RendersChild(Registry& registry, Entity element, bool inText, Entity child,
                  const ConditionalProcessingContext& context) {
  const ElementType type = TypeOf(registry, element);
  const ElementType childType = TypeOf(registry, child);
  if (inText) {
    return childType == ElementType::TSpan || childType == ElementType::A ||
           (childType == ElementType::TextPath && type == ElementType::Text);
  }
  if (childType == ElementType::TSpan || childType == ElementType::TextPath ||
      BehaviorOf(registry, element) == RenderingBehavior::NoTraverseChildren) {
    return false;
  }
  return type != ElementType::Switch || SelectSwitchChild(registry, element, context) == child;
}

/// Get how many elements at the start of a path from the root are rendered, apart from styles.
std::size_t CountRenderedWithoutStyles(Registry& registry, std::span<const Entity> path) {
  const auto& document = registry.ctx().get<SVGDocumentContext>();
  const ConditionalProcessingContext context{.userLanguages = document.userLanguages,
                                             .supportedExtensions = document.supportedExtensions};
  bool inText = false;
  for (std::size_t i = 0; i < path.size(); ++i) {
    if (!CanBeRendered(EntityHandle(registry, path[i]), context) ||
        BehaviorOf(registry, path[i]) == RenderingBehavior::ShadowOnlyChildren ||
        (i > 0 && !RendersChild(registry, path[i - 1], inText, path[i], context))) {
      return i;
    }
    inText = inText || TypeOf(registry, path[i]) == ElementType::Text;
  }
  return path.size();
}

/// Puts the value of a flag back at the end of the scope.
class ScopedFlagRestore {
public:
  explicit ScopedFlagRestore(std::atomic<bool>& flag) : flag_(flag), earlier_(flag.load()) {}
  ~ScopedFlagRestore() { flag_.store(earlier_); }

  ScopedFlagRestore(const ScopedFlagRestore&) = delete;
  ScopedFlagRestore& operator=(const ScopedFlagRestore&) = delete;

private:
  std::atomic<bool>& flag_;
  bool earlier_;
};

/**
 * Computes the styles of a path from the root, and puts the earlier ones back at the end of the
 * scope. The next draw then computes missing styles itself, and reports their warnings. The work is
 * charged to budgets of its own, so that repeated queries do not use up those of the document. The
 * budget of the document family does not count these styles, which are freed at the end of the
 * scope: a refusal there is permanent, and later draws would replace styles with initial ones.
 */
class ScopedPathStyles {
public:
  ScopedPathStyles(Registry& registry, std::span<const Entity> path)
      : registry_(registry), path_(path) {
    earlier_.reserve(path.size());
    for (const Entity element : path) {
      auto* style = registry.try_get<ComputedStyleComponent>(element);
      earlier_.push_back(style ? std::make_optional(std::exchange(*style, {})) : std::nullopt);
    }
    const auto* documentBudget = registry.ctx().find<StyleResourceBudget>();
    std::optional<StyleResourceBudget> budget(
        std::in_place, documentBudget ? documentBudget->limits() : StyleResourceBudget::Limits());
    std::optional<MatchedPropertiesCache> cache(std::in_place,
                                                MatchedPropertiesCache::Scope::Worker);
    std::optional<AnimationResourceBudget> animationBudget;
    if (const auto* documentAnimationBudget = registry.ctx().find<AnimationResourceBudget>()) {
      animationBudget = *documentAnimationBudget;
      animationBudget->resetContextualWork();
    }
    const ScopedContextSwap budgetSwap(registry, budget);
    const ScopedContextSwap cacheSwap(registry, cache);
    const ScopedContextSwap animationBudgetSwap(registry, animationBudget);
    // INVARIANT: These flags describe the styles in the registry, and make the next draw compute
    // all of them again.
    const auto& viewportFontSizes = registry.ctx().emplace<ViewportFontSizeState>();
    const auto& metricFontSizes = registry.ctx().emplace<FontMetricFontSizeState>();
    const ScopedFlagRestore viewportPresent(viewportFontSizes.present);
    const ScopedFlagRestore viewportReplay(viewportFontSizes.needsOwnerReplay);
    const ScopedFlagRestore metricPresent(metricFontSizes.present);
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    StyleSystem().computeStylesFor(registry, path, disabledSink);
  }

  ~ScopedPathStyles() {
    for (std::size_t i = path_.size(); i-- > 0;) {
      if (earlier_[i]) {
        registry_.get<ComputedStyleComponent>(path_[i]) = std::move(*earlier_[i]);
      } else {
        registry_.remove<ComputedStyleComponent>(path_[i]);
      }
    }
  }

  ScopedPathStyles(const ScopedPathStyles&) = delete;
  ScopedPathStyles& operator=(const ScopedPathStyles&) = delete;

  /// Whether `display` hides an element. An element without a style counts as hidden.
  bool hides(Entity element) const {
    const PropertyRegistry* style = registry_.get<ComputedStyleComponent>(element).properties();
    return !style || style->display.get().value() == Display::None;
  }

private:
  Registry& registry_;
  std::span<const Entity> path_;
  std::vector<std::optional<ComputedStyleComponent>> earlier_;
};

}  // namespace

bool CanBeRendered(EntityHandle element, const ConditionalProcessingContext& context) {
  const Registry& registry = *element.registry();
  const ElementType type = TypeOf(registry, element.entity());
  if (type == ElementType::Unknown || IsFilterElementFamily(type) ||
      BehaviorOf(registry, element.entity()) == RenderingBehavior::Nonrenderable) {
    return false;
  }
  const auto* conditional = element.try_get<ConditionalProcessingComponent>();
  return !conditional || EvaluateConditionalProcessing(*conditional, context);
}

Entity FindInnermostRendered(EntityHandle element) {
  Registry& registry = *element.registry();
  std::vector<Entity> path =
      PathFromRoot(registry, registry.ctx().get<SVGDocumentContext>().rootEntity, element.entity());
  path.resize(CountRenderedWithoutStyles(registry, path));

  const ScopedPathStyles styles(registry, path);
  const auto hidden =
      std::ranges::find_if(path, [&](Entity current) { return styles.hides(current); });
  return hidden != path.begin() ? *std::prev(hidden) : Entity(entt::null);
}

}  // namespace donner::svg::components
