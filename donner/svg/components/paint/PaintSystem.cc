#include "donner/svg/components/paint/PaintSystem.h"

#include <algorithm>
#include <optional>
#include <type_traits>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/EvaluatedReferenceComponent.h"
#include "donner/svg/components/PreserveAspectRatioComponent.h"
#include "donner/svg/components/ReferenceResolutionBudget.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/graph/RecursionGuard.h"

namespace donner::svg::components {

bool HasAuthoredPaintTransform(EntityHandle source) {
  const auto isAuthored = [](const Property<CssTransform>& transform) {
    const CssTransform* value = transform.getStoredValue();
    return value != nullptr && !value->isEmpty();
  };
  if (const auto* style = source.try_get<ComputedStyleComponent>(); style && style->properties()) {
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    return isAuthored(LayoutSystem::resolveCssTransform(source, *style, disabledSink));
  }
  const auto* transform = source.try_get<TransformComponent>();
  return transform && isAuthored(transform->transform);
}

namespace {

/// Drops the template reference that an earlier pass resolved for a gradient or pattern whose
/// `href` is now absent or no longer names a paint server of its kind, so that it stops inheriting
/// the old template's attributes and children.
void DropPaintReference(Registry& registry, Entity entity) {
  registry.remove<EvaluatedReferenceComponent<PaintSystem>, ShadowTreeComponent>(entity);
}

void InvalidateInactivePaintReference(Registry& registry, Entity entity) {
  const auto* evaluated = registry.try_get<EvaluatedReferenceComponent<PaintSystem>>(entity);
  if (evaluated && (!HasSvgNamespace(registry, entity) ||
                    !HasSvgNamespace(registry, evaluated->target.entity()))) {
    registry.remove<EvaluatedReferenceComponent<PaintSystem>, ShadowTreeComponent>(entity);
  }
}

ReferenceResolutionBudget& GetReferenceResolutionBudget(Registry& registry) {
  if (!registry.ctx().contains<ReferenceResolutionBudget>()) {
    registry.ctx().emplace<ReferenceResolutionBudget>();
  }
  return registry.ctx().get<ReferenceResolutionBudget>();
}

/**
 * Returns true if the given component does not have any child content other than descriptive
 * elements, per https://www.w3.org/TR/SVG2/pservers.html#PaintServerTemplates
 *
 * @param handle Entity handle to check.
 * @return true if this element has no child content other than structural elements.
 */
bool HasNoStructuralChildren(EntityHandle handle) {
  const Registry& registry = *handle.registry();

  const auto& tree = handle.get<donner::components::TreeComponent>();
  for (auto cur = tree.firstChild(); cur != entt::null;
       cur = registry.get<donner::components::TreeComponent>(cur).nextSibling()) {
    // Non-element nodes (whitespace, comments) and descriptive elements (<title>, <desc>,
    // <metadata>) are never rendered and do not count as structural content per
    // https://www.w3.org/TR/SVG2/pservers.html#PaintServerTemplates.
    const auto* elementType = registry.try_get<ElementTypeComponent>(cur);
    if (!elementType) {
      continue;
    }
    const ElementType type = elementType->type();
    if (type == ElementType::Title || type == ElementType::Desc || type == ElementType::Metadata) {
      continue;
    }

    return false;
  }

  return true;
}

/// Inherits `gradientTransform` / `patternTransform` along \p inheritanceChain when \p handle does
/// not specify its own transform.
void InheritPaintTransform(EntityHandle handle, const std::vector<Entity>& inheritanceChain) {
  Registry& registry = *handle.registry();
  for (const Entity entity : inheritanceChain) {
    const EntityHandle source(registry, entity);
    if (!HasAuthoredPaintTransform(source)) {
      continue;
    }
    if (source == handle) {
      return;
    }
    if (const auto* computed = source.try_get<ComputedLocalTransformComponent>()) {
      const ComputedLocalTransformComponent inherited = *computed;
      handle.emplace_or_replace<ComputedLocalTransformComponent>(inherited);
    } else {
      handle.remove<ComputedLocalTransformComponent>();
    }
    return;
  }
  handle.remove<ComputedLocalTransformComponent>();
}

void ApplyLinearGradientAttributes(EntityHandle source, EntityHandle target) {
  if (!target.all_of<LinearGradientComponent>()) {
    return;
  }
  const auto linear = PresentedLinearGradientComponent(*source.registry(), source.entity());
  if (!linear) {
    return;
  }
  auto& computed = target.get_or_emplace<ComputedLinearGradientComponent>();
  if (linear->x1) {
    computed.x1 = linear->x1.value();
  }
  if (linear->y1) {
    computed.y1 = linear->y1.value();
  }
  if (linear->x2) {
    computed.x2 = linear->x2.value();
  }
  if (linear->y2) {
    computed.y2 = linear->y2.value();
  }
}

void ApplyRadialGradientAttributes(EntityHandle source, EntityHandle target) {
  if (!target.all_of<RadialGradientComponent>()) {
    return;
  }
  const auto radial = PresentedRadialGradientComponent(*source.registry(), source.entity());
  if (!radial) {
    return;
  }
  auto& computed = target.get_or_emplace<ComputedRadialGradientComponent>();
  if (radial->cx) {
    computed.cx = radial->cx.value();
  }
  if (radial->cy) {
    computed.cy = radial->cy.value();
  }
  if (radial->r) {
    computed.r = radial->r.value();
  }
  if (radial->fx) {
    computed.fx = radial->fx.value();
  }
  if (radial->fy) {
    computed.fy = radial->fy.value();
  }
  if (radial->fr) {
    computed.fr = radial->fr.value();
  }
}

void ApplyGradientAttributes(EntityHandle source, EntityHandle target,
                             ComputedGradientComponent& computedGradient) {
  const GradientComponent gradient =
      PresentedGradientComponent(*source.registry(), source.entity());
  if (gradient.gradientUnits) {
    computedGradient.gradientUnits = gradient.gradientUnits.value();
  }
  if (gradient.spreadMethod) {
    computedGradient.spreadMethod = gradient.spreadMethod.value();
  }
  ApplyLinearGradientAttributes(source, target);
  ApplyRadialGradientAttributes(source, target);
}

void ApplyPatternAttributes(EntityHandle source, ComputedPatternComponent& computedPattern) {
  const PatternComponent pattern = PresentedPatternComponent(*source.registry(), source.entity());
  if (pattern.patternUnits) {
    computedPattern.patternUnits = pattern.patternUnits.value();
  }
  if (pattern.patternContentUnits) {
    computedPattern.patternContentUnits = pattern.patternContentUnits.value();
  }
  if (pattern.sizeProperties.x.isSpecified()) {
    computedPattern.sizeProperties.x = pattern.sizeProperties.x;
  }
  if (pattern.sizeProperties.y.isSpecified()) {
    computedPattern.sizeProperties.y = pattern.sizeProperties.y;
  }
  if (pattern.sizeProperties.width.isSpecified()) {
    computedPattern.sizeProperties.width = pattern.sizeProperties.width;
  }
  if (pattern.sizeProperties.height.isSpecified()) {
    computedPattern.sizeProperties.height = pattern.sizeProperties.height;
  }
  if (const auto viewBox = PresentedViewBox(*source.registry(), source.entity())) {
    if (source.any_of<PreserveAspectRatioComponent, AnimatedPreserveAspectRatioComponent>()) {
      computedPattern.preserveAspectRatio =
          PresentedPreserveAspectRatio(*source.registry(), source.entity());
    }
    computedPattern.viewBox = *viewBox;
  }
}

EntityHandle ResolveGradientStopSource(Registry& registry, EntityHandle handle,
                                       const std::vector<Entity>& inheritanceChain) {
  EntityHandle treeEntity = handle;
  RecursionGuard shadowGuard;
  shadowGuard.add(treeEntity);
  bool shadowChainComplete = true;

  while (auto* shadow = treeEntity.try_get<ComputedShadowTreeComponent>()) {
    if (shadow->mainLightRoot() == entt::null) {
      shadowChainComplete = false;
      break;
    }
    treeEntity = EntityHandle(registry, shadow->mainLightRoot());
    if (shadowGuard.hasRecursion(treeEntity)) {
      shadowChainComplete = false;
      break;
    }
    shadowGuard.add(treeEntity);
  }

  if (shadowChainComplete) {
    if (!HasNoStructuralChildren(treeEntity)) {
      return treeEntity;
    }
  } else if (inheritanceChain.size() <= 1) {
    // A standalone gradient with an invalid/recursive shadow root has no valid stop source.
    return EntityHandle();
  }

  // When a circular href chain prevented shadow-tree construction, fall back to the first gradient
  // in the pre-cycle inheritance chain that carries structural children.
  for (Entity entity : inheritanceChain) {
    const EntityHandle candidate(registry, entity);
    if (!HasNoStructuralChildren(candidate)) {
      return candidate;
    }
  }
  return EntityHandle();
}

/// Whether \p last, the end of \p inheritanceChain, has a template that is not in the chain
/// because of the limit on references.
template <typename Component>
bool IsTemplateOverLimit(Registry& registry, const std::vector<Entity>& inheritanceChain,
                         const Component& last) {
  const auto kind = std::is_same_v<Component, PatternComponent>
                        ? ReferenceResolutionBudget::Kind::Pattern
                        : ReferenceResolutionBudget::Kind::Gradient;
  if (!GetReferenceResolutionBudget(registry).stats(kind).rejected) {
    return false;
  }
  const std::optional<ResolvedReference> target = last.href->resolve(registry);
  return target && target->handle.template all_of<Component>() &&
         std::ranges::find(inheritanceChain, target->handle.entity()) == inheritanceChain.end();
}

/// Whether a limit refused style values or an animation of an element in \p inheritanceChain, or
/// the last of them names a template that lost its id or is too far away.
template <typename Component>
bool LacksChainValues(Registry& registry, const std::vector<Entity>& inheritanceChain) {
  if (std::ranges::any_of(inheritanceChain, [&registry](Entity entity) {
        const auto* style = registry.try_get<ComputedStyleComponent>(entity);
        return (style != nullptr && style->isRefused()) || HasLostAnimation(registry, entity);
      })) {
    return true;
  }
  const auto* last = registry.try_get<Component>(inheritanceChain.back());
  return last != nullptr && last->href &&
         (IsReferenceLost(registry, *last->href) ||
          IsTemplateOverLimit(registry, inheritanceChain, *last));
}

/// Adds the stops that are children of \p stopSource to \p computedGradient.
void AppendGradientStops(EntityHandle stopSource, ComputedGradientComponent& computedGradient) {
  const Registry& registry = *stopSource.registry();
  const auto& tree = stopSource.get<donner::components::TreeComponent>();
  for (auto cur = tree.firstChild(); cur != entt::null;
       cur = registry.get<donner::components::TreeComponent>(cur).nextSibling()) {
    if (const auto* stop = registry.try_get<ComputedStopComponent>(cur);
        stop && HasSvgNamespace(registry, cur)) {
      computedGradient.stops.emplace_back(
          GradientStop{stop->properties.offset, stop->properties.stopColor.get().value(),
                       NarrowToFloat(stop->properties.stopOpacity.get().value())});
      const auto* style = registry.try_get<ComputedStyleComponent>(cur);
      computedGradient.lacksRefusedValues =
          computedGradient.lacksRefusedValues || registry.all_of<NoAttributeRoomComponent>(cur) ||
          HasLostAnimation(registry, cur) || (style != nullptr && style->isRefused());
    }
  }
}

}  // namespace

const ComputedStopComponent& PaintSystem::createComputedStop(EntityHandle handle,
                                                             const StopComponent& stop,
                                                             ParseWarningSink& warningSink) {
  if (const auto* computedStop = handle.try_get<ComputedStopComponent>()) {
    return *computedStop;
  }

  const ComputedStyleComponent& style = StyleSystem().computeStyle(handle, warningSink);
  return createComputedStopWithStyle(handle, stop, style, warningSink);
}

void PaintSystem::instantiateAllComputedComponents(Registry& registry,
                                                   ParseWarningSink& warningSink) {
  // Should instantiate <stop> before gradients.
  for (auto view = registry.view<StopComponent, ComputedStyleComponent>(); auto entity : view) {
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    auto [stop, style] = view.get(entity);
    createComputedStopWithStyle(EntityHandle(registry, entity), stop, style, warningSink);
  }

  // Create ComputedGradientComponent for all entities in the registry that have a GradientComponent
  for (auto view = registry.view<GradientComponent>(); auto entity : view) {
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    std::ignore = registry.emplace_or_replace<ComputedGradientComponent>(entity);
  }

  for (auto view = registry.view<ComputedGradientComponent>(); auto entity : view) {
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    auto [computedGradient] = view.get(entity);
    initializeComputedGradient(EntityHandle(registry, entity), computedGradient, warningSink);
  }

  // Create ComputedPatternComponent for all entities in the registry that have a PatternComponent
  for (auto view = registry.view<PatternComponent>(); auto entity : view) {
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    std::ignore = registry.emplace_or_replace<ComputedPatternComponent>(entity);
  }

  for (auto view = registry.view<ComputedPatternComponent>(); auto entity : view) {
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    auto [computedPattern] = view.get(entity);
    initializeComputedPattern(EntityHandle(registry, entity), computedPattern, warningSink);
  }
}

void PaintSystem::createShadowTrees(Registry& registry, ParseWarningSink& warningSink) {
  auto& budget = GetReferenceResolutionBudget(registry);
  budget.reset(ReferenceResolutionBudget::Kind::Gradient);
  budget.reset(ReferenceResolutionBudget::Kind::Pattern);
  createGradientShadowTrees(registry, warningSink);
  createPatternShadowTrees(registry, warningSink);
}

void PaintSystem::initializeComputedGradient(EntityHandle handle,
                                             ComputedGradientComponent& computedGradient,
                                             ParseWarningSink& warningSink) {
  if (computedGradient.initialized) {
    return;
  }

  computedGradient.initialized = true;

  Registry& registry = *handle.registry();

  // INVARIANT: Apply the attributes from the end of the `href` chain back to `handle`. A cyclic
  // chain then keeps every attribute found before the loop closes, and no computed state is read
  // before it is complete.
  const std::vector<Entity> inheritanceChain = getInheritanceChain(handle, warningSink);
  if (handle.all_of<LinearGradientComponent>()) {
    handle.emplace_or_replace<ComputedLinearGradientComponent>();
  }
  if (handle.all_of<RadialGradientComponent>()) {
    handle.emplace_or_replace<ComputedRadialGradientComponent>();
  }
  for (auto it = inheritanceChain.rbegin(); it != inheritanceChain.rend(); ++it) {
    ApplyGradientAttributes(EntityHandle(registry, *it), handle, computedGradient);
  }
  InheritPaintTransform(handle, inheritanceChain);
  if (const auto* style = handle.try_get<ComputedStyleComponent>(); style && style->properties()) {
    computedGradient.colorInterpolation =
        style->properties()->colorInterpolation.getOr(ColorInterpolation::Default);
  }
  computedGradient.userSpaceViewBox = LayoutSystem().getViewBoxAround(handle);

  const Box2d gradientViewBox = LayoutSystem().getViewBoxAround(handle);
  computedGradient.fontMetrics =
      LayoutSystem::resolveFontMetrics(registry, handle.entity(), gradientViewBox);

  computedGradient.lacksRefusedValues =
      LacksChainValues<GradientComponent>(registry, inheritanceChain);
  if (const EntityHandle stopSource =
          ResolveGradientStopSource(registry, handle, inheritanceChain)) {
    AppendGradientStops(stopSource, computedGradient);
  }
}

void PaintSystem::initializeComputedPattern(EntityHandle handle,
                                            ComputedPatternComponent& computedPattern,
                                            ParseWarningSink& warningSink) {
  if (computedPattern.initialized) {
    return;
  }

  computedPattern.initialized = true;

  Registry& registry = *handle.registry();

  const std::vector<Entity> inheritanceChain = getInheritanceChain(handle, warningSink);
  for (auto it = inheritanceChain.rbegin(); it != inheritanceChain.rend(); ++it) {
    ApplyPatternAttributes(EntityHandle(registry, *it), computedPattern);
  }
  computedPattern.lacksRefusedValues =
      LacksChainValues<PatternComponent>(registry, inheritanceChain);
  InheritPaintTransform(handle, inheritanceChain);

  const auto& style = handle.get<ComputedStyleComponent>();

  // SPEC: SVG 2 section 14.3.1 (Attributes of pattern): with `objectBoundingBox`, the lengths and
  // percentages are fractions of the bounding box.
  const Box2d tileViewBox = (computedPattern.patternUnits == PatternUnits::ObjectBoundingBox)
                                ? Box2d(Vector2d(), Vector2d(1.0, 1.0))
                                : LayoutSystem().getViewBoxAround(handle);

  const FontMetrics patternFontMetrics =
      LayoutSystem::resolveFontMetrics(registry, handle.entity(), tileViewBox);
  const auto computeTile = [&](const SizedElementProperties& sizeProperties,
                               ParseWarningSink& sink) {
    return LayoutSystem().computeSizeProperties(handle, sizeProperties,
                                                style.properties()->unparsedProperties, tileViewBox,
                                                patternFontMetrics, sink);
  };
  const auto hasArea = [](const Box2d& box) { return box.width() > 0.0 && box.height() > 0.0; };
  computedPattern.tileRect = computeTile(computedPattern.sizeProperties, warningSink);
  if (!hasArea(computedPattern.tileRect)) {
    SizedElementProperties sizeAtOrigin = computedPattern.sizeProperties;
    sizeAtOrigin.x = SizedElementProperties().x;
    sizeAtOrigin.y = SizedElementProperties().y;
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    computedPattern.isTileSizeLost = hasArea(computeTile(sizeAtOrigin, disabledSink));
  }
}

std::vector<Entity> PaintSystem::getInheritanceChain(EntityHandle handle,
                                                     ParseWarningSink& warningSink) {
  std::vector<Entity> inheritanceChain;
  inheritanceChain.push_back(handle);

  // If there's an href, first fill the computed component with defaults from that.
  {
    RecursionGuard guard;
    guard.add(handle);
    auto& budget = GetReferenceResolutionBudget(*handle.registry());
    const ReferenceResolutionBudget::Kind kind = handle.all_of<PatternComponent>()
                                                     ? ReferenceResolutionBudget::Kind::Pattern
                                                     : ReferenceResolutionBudget::Kind::Gradient;

    EntityHandle current = handle;
    while (const auto* ref = current.try_get<EvaluatedReferenceComponent<PaintSystem>>()) {
      const bool alreadyRejected = budget.stats(kind).rejected;
      if (!budget.reserve(kind, inheritanceChain.size())) {
        if (!alreadyRejected) {
          warningSink.add(ParseDiagnostic::Warning("Paint inheritance resource limit exceeded",
                                                   FileOffset::Offset(0)));
        }
        break;
      }
      if (guard.hasRecursion(ref->target)) {
        {
          ParseDiagnostic err;
          err.reason = "Circular paint inheritance detected";
          warningSink.add(std::move(err));
        }

        // Note that in the case of recursion, we simply stop evaluating the inheritance instead
        // of treating the gradient as invalid.
        break;
      }

      guard.add(ref->target);

      inheritanceChain.push_back(ref->target);
      current = ref->target;
    }
  }

  return inheritanceChain;
}

const ComputedStopComponent& PaintSystem::createComputedStopWithStyle(
    EntityHandle handle, const StopComponent& stop, const ComputedStyleComponent& style,
    ParseWarningSink& warningSink) {
  return handle.emplace_or_replace<ComputedStopComponent>(
      PresentedStopProperties(*handle.registry(), handle.entity(), stop.properties), style,
      style.properties()->unparsedProperties, warningSink);
}

// Instantiate shadow trees for valid "href" attributes in gradient elements for all elements in
// the registry
void PaintSystem::createGradientShadowTrees(Registry& registry, ParseWarningSink& warningSink) {
  auto& budget = GetReferenceResolutionBudget(registry);
  for (auto view = registry.view<GradientComponent>(); auto entity : view) {
    InvalidateInactivePaintReference(registry, entity);
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    const auto& [gradient] = view.get(entity);
    bool referenced = false;

    if (gradient.href) {
      if (!budget.reserve(ReferenceResolutionBudget::Kind::Gradient, 1)) {
        warningSink.add(ParseDiagnostic::Warning("Gradient reference resource limit exceeded",
                                                 FileOffset::Offset(0)));
        break;
      }
      // Resolve the href to its entity and confirm its a gradient
      if (auto resolvedReference = gradient.href.value().resolve(registry)) {
        const EntityHandle resolvedHandle = resolvedReference.value().handle;
        if (resolvedHandle.all_of<GradientComponent>()) {
          referenced = true;
          registry.emplace_or_replace<EvaluatedReferenceComponent<PaintSystem>>(entity,
                                                                                resolvedHandle);

          // If this element has no children, create a shadow tree to clone the `<stop>` elements
          // under this element.
          //
          // From https://www.w3.org/TR/SVG2/pservers.html#PaintServerTemplates
          // > Furthermore, if the current element does not have any child content other than
          // > descriptive elements, than the child content of the template element is cloned to
          // > replace it.
          if (HasNoStructuralChildren(EntityHandle(registry, entity))) {
            // Success: Create the shadow
            registry.get_or_emplace<ShadowTreeComponent>(entity).setMainHref(gradient.href->href);
          } else {
            registry.remove<ShadowTreeComponent>(entity);
          }
        } else {
          ParseDiagnostic err;
          err.reason = "Gradient element href=\"" + gradient.href.value().href +
                       "\" attribute points to a non-gradient element, inheritance "
                       "ignored";
          warningSink.add(std::move(err));
        }
      }
    }
    if (!referenced) {
      DropPaintReference(registry, entity);
    }
  }
}

void PaintSystem::createPatternShadowTrees(Registry& registry, ParseWarningSink& warningSink) {
  auto& budget = GetReferenceResolutionBudget(registry);
  for (auto view = registry.view<PatternComponent>(); auto entity : view) {
    InvalidateInactivePaintReference(registry, entity);
    if (!HasSvgNamespace(registry, entity)) {
      continue;
    }
    const auto& [pattern] = view.get(entity);
    bool referenced = false;

    if (pattern.href) {
      if (!budget.reserve(ReferenceResolutionBudget::Kind::Pattern, 1)) {
        warningSink.add(ParseDiagnostic::Warning("Pattern reference resource limit exceeded",
                                                 FileOffset::Offset(0)));
        break;
      }
      if (auto resolvedReference = pattern.href.value().resolve(registry)) {
        const EntityHandle resolvedHandle = resolvedReference.value().handle;
        if (resolvedHandle.all_of<PatternComponent>()) {
          referenced = true;
          registry.emplace_or_replace<EvaluatedReferenceComponent<PaintSystem>>(entity,
                                                                                resolvedHandle);

          if (HasNoStructuralChildren(EntityHandle(registry, entity))) {
            registry.get_or_emplace<ShadowTreeComponent>(entity).setMainHref(pattern.href->href);
          } else {
            registry.remove<ShadowTreeComponent>(entity);
          }
        } else {
          ParseDiagnostic err;
          err.reason = "Pattern element href=\"" + pattern.href.value().href +
                       "\" attribute points to a non-pattern element, inheritance "
                       "ignored";
          warningSink.add(std::move(err));
        }
      }
    }
    if (!referenced) {
      DropPaintReference(registry, entity);
    }
  }
}

}  // namespace donner::svg::components
