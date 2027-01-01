#include "donner/svg/components/animation/AnimationLoss.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/animation/AnimateMotionComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationStateComponent.h"
#include "donner/svg/components/animation/AnimationTimeline.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/SelectorDependencySummary.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/Property.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::svg::components {
namespace {

std::optional<RcString> AuthoredHref(const Registry& registry, Entity entity) {
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
  if (!attributes) {
    return std::nullopt;
  }
  const std::optional<RcString> href = attributes->getAttribute("href");
  return href ? href : xml::components::FindXLinkAttribute(registry, entity, *attributes, "href");
}

/// One bit for each property, in the order of \ref PropertyRegistry::allProperties.
using PropertySet = std::bitset<PropertyRegistry::numProperties()>;

const std::array<std::string_view, PropertyRegistry::numProperties()>& PropertyNames() {
  static const auto kNames = [] {
    std::array<std::string_view, PropertyRegistry::numProperties()> names;
    const PropertyRegistry registry;
    const auto properties = registry.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>(
        [&](auto i) { names[i.value] = std::get<i.value>(properties).name; });
    return names;
  }();
  return kNames;
}

/// The property that the attribute \p name sets, or an empty set if no element inherits it.
PropertySet InheritedProperty(std::string_view name) {
  PropertySet result;
  if (PropertyRegistry::isPresentationAttributeInherited(name)) {
    result.set(static_cast<std::size_t>(std::ranges::find(PropertyNames(), name) -
                                        PropertyNames().begin()));
  }
  return result;
}

/// The inherited properties that an element with \p style takes from its parent.
PropertySet PropertiesFromParent(const PropertyRegistry& style) {
  PropertySet result;
  const auto properties = style.allProperties();
  PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto i) {
    const auto& property = std::get<i.value>(properties);
    if constexpr (std::decay_t<decltype(property)>::kCascadeMode != PropertyCascade::None) {
      // INVARIANT: If the parent has no value, the state stays that of the declaration.
      result[i.value] = property.inherited || property.state == PropertyState::NotSet ||
                        property.state == PropertyState::Inherit ||
                        property.state == PropertyState::ExplicitUnset;
    }
  });
  return result;
}

/// The element that \p entity is or is a copy of.
Entity ElementOf(const Registry& registry, Entity entity) {
  const auto* shadow = registry.try_get<ShadowEntityComponent>(entity);
  return shadow != nullptr ? shadow->lightEntity : entity;
}

/// Whether only text uses the inherited property \p name. The font also changes lengths in `ex` and
/// `ch`, which do not count.
bool IsTextProperty(std::string_view name) {
  constexpr std::array<std::string_view, 9> kNames = {
      "direction",   "dominant-baseline",    "letter-spacing", "line-height",  "overflow-wrap",
      "white-space", "white-space-collapse", "word-spacing",   "writing-mode",
  };
  return name.starts_with("font-") || name.starts_with("text-") ||
         std::ranges::find(kNames, name) != kNames.end();
}

/// \ref UsesInheritedProperty for the properties of paint.
bool UsesPaintProperty(const Registry& registry, Entity entity, ElementType type,
                       std::string_view name) {
  constexpr std::array kTypesWithoutPaint = {
      ElementType::A,    ElementType::ClipPath,       ElementType::Defs,
      ElementType::G,    ElementType::LinearGradient, ElementType::Marker,
      ElementType::Mask, ElementType::Pattern,        ElementType::RadialGradient,
      ElementType::SVG,  ElementType::Symbol,
  };
  // INVARIANT: The colors of a stop or a filter primitive can be `currentColor`.
  if (type == ElementType::Stop || IsFilterElementFamily(type)) {
    return name == "color";
  }
  // INVARIANT: The filter of a group can read the paint of the group. Its colors, and those of a
  // gradient in `mask-image`, can be `currentColor`.
  const PropertyRegistry& style = *registry.get<ComputedStyleComponent>(entity).properties();
  const auto* filter = style.filter.getStoredValue();
  return (filter != nullptr && !filter->empty()) || (name == "color" && style.hasMaskLayers()) ||
         std::ranges::find(kTypesWithoutPaint, type) == kTypesWithoutPaint.end();
}

/// Whether \p entity uses the inherited property \p name itself, and does not only pass it on to
/// its children. \p entity is an element or a copy of one, and has a computed style.
bool UsesInheritedProperty(const Registry& registry, Entity entity, std::string_view name) {
  // INVARIANT: Each element uses these for its lengths, or to blend its colors.
  if (name == "font-size" || name == "color-interpolation" ||
      name == "color-interpolation-filters") {
    return true;
  }
  // INVARIANT: These two change nothing that is drawn.
  if (name == "pointer-events" || name == "cursor") {
    return false;
  }
  const ElementType type = registry.get<ElementTypeComponent>(ElementOf(registry, entity)).type();
  if (IsTextProperty(name)) {
    constexpr std::array kTextTypes = {ElementType::Text, ElementType::TextPath, ElementType::TSpan,
                                       ElementType::Use};
    return std::ranges::find(kTextTypes, type) != kTextTypes.end();
  }
  return UsesPaintProperty(registry, entity, type, name);
}

/// Whether the attribute \p name of an element can set any property, as a list of declarations or
/// because a rule of a style sheet names its value.
bool CanSetEveryProperty(const Registry& registry, std::string_view name, const RcString& value) {
  if (name != "id" && name != "class") {
    return name == "style";
  }
  const auto namesValue = [&](const StylesheetComponent& sheet) {
    const SelectorDependencySummary& summary = sheet.dependencySummary;
    return name == "id" ? summary.idDependency(value) != 0
                        : std::ranges::any_of(StringUtils::SplitAsciiWhitespace(value),
                                              [&summary](std::string_view className) {
                                                return summary.classDependency(className) != 0;
                                              });
  };
  for (const auto& [entity, sheet] : registry.view<const StylesheetComponent>().each()) {
    if (sheet.isActive() && namesValue(sheet)) {
      return true;
    }
  }
  return false;
}

/// Marks the elements that lack the value of an animation, and the elements and copies that inherit
/// a lost value.
class LossMarker {
public:
  explicit LossMarker(Registry& registry) : registry_(registry) {}

  /// Marks the target of \p animation.
  void markTarget(Entity animation) {
    // INVARIANT: Read the attributes themselves. Past the limit on animation attributes the parsed
    // ones are those of an earlier frame.
    const std::optional<RcString> href = AuthoredHref(registry_, animation);
    const Entity target =
        href ? FindAttachedEntityById(registry_, Reference(*href).sameDocumentId(registry_))
             : registry_.get<donner::components::TreeComponent>(animation).parent();
    if (target == entt::null) {
      return;
    }
    registry_.emplace_or_replace<LostAnimationTag>(target);
    const auto* attributes = registry_.try_get<donner::components::AttributesComponent>(animation);
    const std::optional<RcString> property =
        attributes ? attributes->getAttribute("attributeName") : std::nullopt;
    if (property) {
      lost_[target] |= InheritedProperty(*property);
    }
  }

  /// Notes the inherited properties that \p element set with the attributes that it lost.
  void addLostAttributes(Entity element) {
    const auto* attributes = registry_.try_get<donner::components::AttributesComponent>(element);
    if (attributes == nullptr) {
      return;
    }
    for (const xml::XMLQualifiedNameRef& name : attributes->attributes()) {
      if (!name.namespacePrefix.empty()) {
        continue;
      }
      if (CanSetEveryProperty(registry_, name.name, attributes->getAttribute(name).value())) {
        lost_[element].set();
        return;
      }
      lost_[element] |= InheritedProperty(name.name);
    }
  }

  /// Marks what inherits a lost value. Call this once, after all lost values are known.
  void markInheritingElements() {
    if (lost_.empty()) {
      return;
    }
    std::vector<std::pair<Entity, PropertySet>> pending(lost_.begin(), lost_.end());
    for (const auto& [copy, shadow] : registry_.view<const ShadowEntityComponent>().each()) {
      if (const auto it = lost_.find(shadow.lightEntity); it != lost_.end()) {
        pending.emplace_back(copy, it->second);
      }
      if (registry_.get<donner::components::TreeComponent>(copy).parent() == entt::null) {
        rootsByParent_[registry_.get<donner::components::TreeComponent>(shadow.lightEntity)
                           .parent()]
            .push_back(copy);
      }
    }
    // INVARIANT: Enter each element once for each property, or many lost values of nested elements
    // take quadratic time.
    std::unordered_map<Entity, PropertySet> passedOn;
    while (!pending.empty()) {
      const auto [parent, lost] = pending.back();
      pending.pop_back();
      const PropertySet added = lost & ~passedOn[parent];
      if (added.none()) {
        continue;
      }
      passedOn[parent] |= added;
      for (const Entity child : styleChildren(parent)) {
        if (const PropertySet inherited = markChild(child, added); inherited.any()) {
          pending.emplace_back(child, inherited);
        }
      }
    }
  }

private:
  /// The elements and copies that inherit from \p parent. The root of a copy without a parent, such
  /// as that of a pattern, inherits from the place of its element in the document. An element that
  /// a
  /// `<use>` of another document shows inherits from that `<use>`.
  std::vector<Entity> styleChildren(Entity parent) const {
    std::vector<Entity> result;
    if (const auto it = rootsByParent_.find(parent); it != rootsByParent_.end()) {
      result = it->second;
    }
    for (Entity child = registry_.get<donner::components::TreeComponent>(parent).firstChild();
         child != entt::null;
         child = registry_.get<donner::components::TreeComponent>(child).nextSibling()) {
      if (child != ExternalUseInstanceRoot(registry_)) {
        result.push_back(child);
      }
    }
    return result;
  }

  /// Marks \p child if it uses one of the values \p lost of its parent.
  /// @return The ones that it inherits.
  PropertySet markChild(Entity child, const PropertySet& lost) {
    const auto* style = registry_.try_get<ComputedStyleComponent>(child);
    if (style == nullptr || style->properties() == nullptr) {
      return PropertySet();
    }
    const PropertySet inherited = lost & PropertiesFromParent(*style->properties());
    for (std::size_t i = 0; i < inherited.size(); ++i) {
      if (inherited[i] && UsesInheritedProperty(registry_, child, PropertyNames()[i])) {
        registry_.emplace_or_replace<LostInheritedValueTag>(child);
        break;
      }
    }
    return inherited;
  }

  Registry& registry_;
  /// For each element, the inherited properties whose value it lost.
  std::unordered_map<Entity, PropertySet> lost_;
  /// For each element, the roots of copies without a parent that inherit from it.
  std::unordered_map<Entity, std::vector<Entity>> rootsByParent_;
};

/// Whether \p animation sets a value at the time of this frame. Needs a resolved timeline.
bool IsInEffect(const Registry& registry, Entity animation) {
  const auto* state = registry.try_get<AnimationStateComponent>(animation);
  return state != nullptr &&
         (state->phase == AnimationPhase::Active ||
          (state->phase == AnimationPhase::After &&
           registry.get<AnimationTimingComponent>(animation).fill == AnimationFill::Freeze));
}

/// The ids that the `begin` and `end` of \p animation name.
std::vector<RcString> TimingSourceIds(const Registry& registry, Entity animation) {
  std::vector<RcString> ids;
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(animation);
  for (const std::string_view name : {"begin", "end"}) {
    const std::optional<RcString> value =
        attributes ? attributes->getAttribute(name) : std::nullopt;
    const auto times = value ? ParseAnimationTimeList(*value) : std::nullopt;
    if (!times) {
      continue;
    }
    for (const AnimationTimeSpecifier& time : *times) {
      if (!time.sourceId.empty()) {
        ids.emplace_back(time.sourceId);
      }
    }
  }
  return ids;
}

/// The animations of \p animations that wait for an element that lost its id, directly or through
/// other animations.
std::unordered_set<Entity> AnimationsWithLostTiming(Registry& registry,
                                                    const std::vector<Entity>& animations) {
  std::unordered_map<Entity, std::vector<Entity>> dependents;
  std::vector<Entity> pending;
  for (const Entity animation : animations) {
    for (const RcString& id : TimingSourceIds(registry, animation)) {
      if (IsIdLost(registry, id)) {
        pending.push_back(animation);
      } else {
        dependents[FindAttachedEntityById(registry, id)].push_back(animation);
      }
    }
  }
  std::unordered_set<Entity> result;
  while (!pending.empty()) {
    const Entity animation = pending.back();
    pending.pop_back();
    if (!result.insert(animation).second) {
      continue;
    }
    if (const auto it = dependents.find(animation); it != dependents.end()) {
      pending.insert(pending.end(), it->second.begin(), it->second.end());
    }
  }
  return result;
}

/// Whether the `<mpath>` of \p motion lost its attributes, or the element it names lost its id, or
/// an animation of one of them is lost.
bool LacksMotionPath(Registry& registry, Entity motion) {
  Entity child = registry.get<donner::components::TreeComponent>(motion).firstChild();
  while (child != entt::null &&
         !(registry.all_of<MPathComponent>(child) && HasSvgNamespace(registry, child))) {
    child = registry.get<donner::components::TreeComponent>(child).nextSibling();
  }
  if (child == entt::null) {
    return false;
  }
  if (registry.any_of<NoAttributeRoomComponent, LostAnimationTag>(child)) {
    return true;
  }
  const std::optional<RcString> href = AuthoredHref(registry, child);
  if (!href) {
    return false;
  }
  const Reference reference(*href);
  const Entity target = FindAttachedEntityById(registry, reference.sameDocumentId(registry));
  return target != entt::null ? HasLostAnimation(registry, target, /*withInherited=*/false)
                              : IsReferenceLost(registry, reference);
}

/// Whether a limit refused an animation of the document of \p registry, or can have done so.
bool CanLackAnimations(Registry& registry) {
  const auto& budget = registry.ctx().get<AnimationResourceBudget>();
  return (budget.rejected() || budget.refusedValues() > 0 ||
          HasElementWithoutAttributes(registry)) &&
         registry.ctx().get<ResourceManagerContext>().processingMode() !=
             ProcessingMode::SecureStatic;
}

std::vector<Entity> AttachedAnimations(const Registry& registry) {
  std::vector<Entity> animations;
  for (const Entity entity : registry.view<const AnimationTimingComponent>()) {
    if (IsEntityAttachedToDocument(registry, entity) && HasSvgNamespace(registry, entity)) {
      animations.push_back(entity);
    }
  }
  return animations;
}

/// Whether the limits on animation work rejected this frame, and \p animation would have an effect
/// in it.
bool IsRejected(const Registry& registry, Entity animation) {
  const auto& budget = registry.ctx().get<AnimationResourceBudget>();
  return budget.rejected() && (budget.timelineRejected() || IsInEffect(registry, animation));
}

/// Whether a limit refused the value of \p animation in this frame.
bool LacksValue(const Registry& registry, Entity animation) {
  // INVARIANT: Ask whether it is in effect. A rejected frame does not sample every animation, so
  // the mark can be that of an earlier frame.
  return IsInEffect(registry, animation) &&
         registry.get<AnimationStateComponent>(animation).lacksValue;
}

/// Marks the targets of the animations that were rejected, or lost their value, their attributes or
/// the animation that they wait for.
void MarkTargetsOfRefusedAnimations(Registry& registry, const std::vector<Entity>& animations,
                                    LossMarker& marker) {
  const std::unordered_set<Entity> withLostTiming =
      HasElementWithoutAttributes(registry) ? AnimationsWithLostTiming(registry, animations)
                                            : std::unordered_set<Entity>();
  for (const Entity animation : animations) {
    if (IsRejected(registry, animation) || LacksValue(registry, animation) ||
        registry.all_of<NoAttributeRoomComponent>(animation) ||
        withLostTiming.contains(animation)) {
      marker.markTarget(animation);
    }
  }
}

void MarkTargetsOfMotionsWithoutPath(Registry& registry, const std::vector<Entity>& animations,
                                     LossMarker& marker) {
  for (const Entity animation : animations) {
    if (registry.all_of<AnimateMotionComponent>(animation) && IsInEffect(registry, animation) &&
        LacksMotionPath(registry, animation)) {
      marker.markTarget(animation);
    }
  }
}

}  // namespace

void MarkLostValues(Registry& registry) {
  registry.clear<LostAnimationTag, LostInheritedValueTag>();
  LossMarker marker(registry);
  if (CanLackAnimations(registry)) {
    const std::vector<Entity> animations = AttachedAnimations(registry);
    MarkTargetsOfRefusedAnimations(registry, animations, marker);
    // INVARIANT: Look at the motion paths last, because a path can lack an animation too.
    MarkTargetsOfMotionsWithoutPath(registry, animations, marker);
  }
  for (const Entity element : registry.view<const AttachedWithoutAttributesTag>()) {
    marker.addLostAttributes(element);
  }
  marker.markInheritingElements();
}

}  // namespace donner::svg::components
