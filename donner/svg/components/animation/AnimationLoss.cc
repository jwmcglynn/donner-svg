#include "donner/svg/components/animation/AnimationLoss.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/animation/AnimateMotionComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationStateComponent.h"
#include "donner/svg/components/animation/AnimationSystem.h"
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

/// The inherited properties whose value an element lost, with an animation or its attributes.
/// Copies of the element do not have this.
struct LostPropertiesComponent {
  PropertySet properties;
};

/// The inherited properties for which the children of an element or a copy get no value, because it
/// lost the value or inherits a lost one.
struct LostForChildrenComponent {
  PropertySet properties;
};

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

/// The inherited properties that an element with \p style takes from its parent. That is always so
/// for the font size, because an own one can be in `em` or in percent. The style only has pixels.
PropertySet PropertiesFromParent(const PropertyRegistry& style) {
  PropertySet result;
  const auto properties = style.allProperties();
  PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto i) {
    const auto& property = std::get<i.value>(properties);
    if constexpr (std::decay_t<decltype(property)>::kCascadeMode != PropertyCascade::None) {
      // INVARIANT: If the parent has no value, the state stays that of the declaration.
      result[i.value] = property.inherited || property.state == PropertyState::NotSet ||
                        property.state == PropertyState::Inherit ||
                        property.state == PropertyState::ExplicitUnset ||
                        property.name == "font-size";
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

/// Finds out whether a rule of an active style sheet names an id or a class. All elements of a
/// frame share the allowance of lookups.
class RuleNames {
public:
  explicit RuleNames(const Registry& registry) {
    for (const auto& [entity, sheet] : registry.view<const StylesheetComponent>().each()) {
      if (sheet.isActive()) {
        sheets_.push_back(&sheet.dependencySummary);
      }
    }
  }

  /// Whether a rule names the id \p value, or, for the attribute `class`, a class in it. Past the
  /// allowance the answer is yes, which can only hide too much.
  bool canName(std::string_view attribute, const RcString& value) {
    if (attribute == "id") {
      return canName(value, &SelectorDependencySummary::idDependency);
    }
    return std::ranges::any_of(
        StringUtils::SplitAsciiWhitespace(value), [this](std::string_view className) {
          return canName(className, &SelectorDependencySummary::classDependency);
        });
  }

  /// The lookups so far.
  std::size_t lookups() const { return lookups_; }

private:
  static constexpr std::size_t kMaximumLookups = 65536;

  bool canName(std::string_view name,
               std::uint8_t (SelectorDependencySummary::*dependency)(std::string_view) const) {
    return std::ranges::any_of(sheets_, [&](const SelectorDependencySummary* sheet) {
      return lookups_ == kMaximumLookups || (++lookups_, (sheet->*dependency)(name) != 0);
    });
  }

  std::vector<const SelectorDependencySummary*> sheets_;
  std::size_t lookups_ = 0;
};

/// Whether the attribute \p name of an element can set any property, as a list of declarations or
/// because a rule of a style sheet names its value.
bool CanSetEveryProperty(RuleNames& ruleNames, std::string_view name, const RcString& value) {
  return name == "style" || ((name == "id" || name == "class") && ruleNames.canName(name, value));
}

/// Marks the target of \p animation, which lacks its value.
void MarkTarget(Registry& registry, Entity animation) {
  // INVARIANT: Read the attributes themselves. Past the limit on animation attributes the parsed
  // ones are those of an earlier frame.
  const std::optional<RcString> href = AuthoredHref(registry, animation);
  const Entity target =
      href ? FindAttachedEntityById(registry, Reference(*href).sameDocumentId(registry))
           : registry.get<donner::components::TreeComponent>(animation).parent();
  if (target == entt::null) {
    return;
  }
  registry.emplace_or_replace<LostAnimationTag>(target);
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(animation);
  const std::optional<RcString> property =
      attributes ? attributes->getAttribute("attributeName") : std::nullopt;
  if (property) {
    registry.get_or_emplace<LostPropertiesComponent>(target).properties |=
        InheritedProperty(*property);
  }
}

/// Notes the inherited properties that \p element set with the attributes that it lost.
void NoteLostAttributes(Registry& registry, RuleNames& ruleNames, Entity element) {
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(element);
  if (attributes == nullptr) {
    return;
  }
  PropertySet& lost = registry.get_or_emplace<LostPropertiesComponent>(element).properties;
  for (const xml::XMLQualifiedNameRef& name : attributes->attributes()) {
    if (!name.namespacePrefix.empty()) {
      continue;
    }
    if (CanSetEveryProperty(ruleNames, name.name, attributes->getAttribute(name).value())) {
      lost.set();
      return;
    }
    lost |= InheritedProperty(name.name);
  }
}

/// \ref NoteLostAttributes for each element of the document without room for its attributes.
void NoteAllLostAttributes(Registry& registry) {
  const auto elements = registry.view<const AttachedWithoutAttributesTag>();
  if (elements.empty()) {
    return;
  }
  RuleNames ruleNames(registry);
  for (const Entity element : elements) {
    NoteLostAttributes(registry, ruleNames, element);
  }
  if (auto* renderState = registry.ctx().find<RenderTreeState>()) {
    renderState->counters.lostValueVisits += ruleNames.lookups();
  }
}

/// The entity that \p entity, an element or a copy, inherits from, or null. The root of a copy
/// without a parent, such as that of a pattern, inherits from the place of its element in the
/// document. An element that a `<use>` of another document shows inherits from that `<use>`.
Entity StyleParent(const Registry& registry, Entity entity) {
  if (entity == ExternalUseInstanceRoot(registry)) {
    return entt::null;
  }
  const Entity parent = registry.get<donner::components::TreeComponent>(entity).parent();
  return parent != entt::null
             ? parent
             : registry.get<donner::components::TreeComponent>(ElementOf(registry, entity))
                   .parent();
}

/// The lost values that \p entity, an element or a copy, inherits. Marks it if it uses one.
PropertySet InheritLosses(Registry& registry, Entity entity) {
  const Entity parent = StyleParent(registry, entity);
  const auto* lost =
      parent != entt::null ? registry.try_get<LostForChildrenComponent>(parent) : nullptr;
  const auto* style = registry.try_get<ComputedStyleComponent>(entity);
  if (lost == nullptr || style == nullptr || style->properties() == nullptr) {
    return PropertySet();
  }
  const PropertySet inherited = lost->properties & PropertiesFromParent(*style->properties());
  for (std::size_t i = 0; i < inherited.size(); ++i) {
    if (inherited[i] && UsesInheritedProperty(registry, entity, PropertyNames()[i])) {
      registry.emplace_or_replace<LostInheritedValueTag>(entity);
      break;
    }
  }
  return inherited;
}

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

/// The animations of the document that can have an effect at some time. One that lost its
/// attributes is among them, because it is not known whether it had a condition that fails.
std::vector<Entity> AnimationsThatCanRun(Registry& registry) {
  std::vector<Entity> animations;
  SvgNamespaceResults namespaces;
  for (const Entity entity : registry.view<const AnimationTimingComponent>()) {
    if (IsEntityAttachedToDocument(registry, entity) &&
        CanAnimationRun(registry, entity, namespaces)) {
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
void MarkTargetsOfRefusedAnimations(Registry& registry, const std::vector<Entity>& animations) {
  const std::unordered_set<Entity> withLostTiming =
      HasElementWithoutAttributes(registry) ? AnimationsWithLostTiming(registry, animations)
                                            : std::unordered_set<Entity>();
  for (const Entity animation : animations) {
    if (IsRejected(registry, animation) || LacksValue(registry, animation) ||
        registry.all_of<NoAttributeRoomComponent>(animation) ||
        withLostTiming.contains(animation)) {
      MarkTarget(registry, animation);
    }
  }
}

void MarkTargetsOfMotionsWithoutPath(Registry& registry, const std::vector<Entity>& animations) {
  for (const Entity animation : animations) {
    if (registry.all_of<AnimateMotionComponent>(animation) && IsInEffect(registry, animation) &&
        LacksMotionPath(registry, animation)) {
      MarkTarget(registry, animation);
    }
  }
}

}  // namespace

void MarkInheritedLosses(Registry& registry, Entity root) {
  if (registry.view<const LostPropertiesComponent>().empty()) {
    return;
  }
  // INVARIANT: This visits a parent before its children, which read what it lost.
  donner::components::ForAllChildrenRecursive(
      EntityHandle(registry, root), [&registry](EntityHandle entity) {
        PropertySet lost = InheritLosses(registry, entity.entity());
        if (const auto* own =
                registry.try_get<LostPropertiesComponent>(ElementOf(registry, entity.entity()))) {
          lost |= own->properties;
        }
        if (lost.any()) {
          entity.emplace_or_replace<LostForChildrenComponent>(lost);
        }
      });
}

void MarkLostValues(Registry& registry) {
  registry.clear<LostAnimationTag, LostInheritedValueTag, LostPropertiesComponent,
                 LostForChildrenComponent>();
  if (CanLackAnimations(registry)) {
    const std::vector<Entity> animations = AnimationsThatCanRun(registry);
    MarkTargetsOfRefusedAnimations(registry, animations);
    // INVARIANT: Look at the motion paths last, because a path can lack an animation too.
    MarkTargetsOfMotionsWithoutPath(registry, animations);
  }
  NoteAllLostAttributes(registry);
  MarkInheritedLosses(registry, registry.ctx().get<SVGDocumentContext>().rootEntity);
  for (const Entity copy : registry.view<const ShadowEntityComponent>()) {
    if (registry.get<donner::components::TreeComponent>(copy).parent() == entt::null) {
      MarkInheritedLosses(registry, copy);
    }
  }
}

}  // namespace donner::svg::components
