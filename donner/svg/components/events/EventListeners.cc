#include "donner/svg/components/events/EventListeners.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include "donner/base/VectorUtils.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"

namespace donner::svg::components {

namespace {

/// Get the listeners of \p target, or null. The result is const if \p registry is.
template <typename RegistryType>
auto FindComponent(RegistryType& registry, Entity target)
    -> decltype(registry.template try_get<EventListenersComponent>(target)) {
  if (target != entt::null) {
    return registry.valid(target) ? registry.template try_get<EventListenersComponent>(target)
                                  : nullptr;
  }
  auto* listeners = registry.ctx().template find<DocumentEventListeners>();
  return listeners != nullptr ? &listeners->document : nullptr;
}

/// Whether event attributes of the document run.
bool HasScripts(const Registry& registry) {
  const auto* context = registry.ctx().find<SVGDocumentContext>();
  return context != nullptr && context->hasScriptHost();
}

/// Whether there is an event attribute for events with this name.
bool HasEventAttribute(std::string_view type) {
  // SPEC: SVG 2, section 15.8 (Event attributes). These are the names that Donner supports. An
  // event with a name of the application never runs an attribute.
  static constexpr std::array kTypes = std::to_array<std::string_view>({
      "auxclick",   "blur",          "click",       "contextmenu",  "dblclick",     "focus",
      "focusin",    "focusout",      "keydown",     "keypress",     "keyup",        "load",
      "mousedown",  "mouseenter",    "mouseleave",  "mousemove",    "mouseout",     "mouseover",
      "mouseup",    "pointercancel", "pointerdown", "pointerenter", "pointerleave", "pointermove",
      "pointerout", "pointerover",   "pointerup",   "wheel",
  });
  static_assert(std::ranges::is_sorted(kTypes));
  return std::ranges::binary_search(kTypes, type);
}

/// Event attribute name for an animation timing event, or empty for other event types.
std::string_view AnimationEventAttribute(std::string_view type) {
  if (type == "beginEvent") {
    return "onbegin";
  }
  if (type == "endEvent") {
    return "onend";
  }
  if (type == "repeatEvent") {
    return "onrepeat";
  }
  return {};
}

/// Whether \p target is a declarative SVG animation element.
bool IsAnimationElement(const Registry& registry, Entity target) {
  const auto* elementType = registry.try_get<ElementTypeComponent>(target);
  if (elementType == nullptr) {
    return false;
  }
  const ElementType type = elementType->type();
  return type == ElementType::Animate || type == ElementType::AnimateMotion ||
         type == ElementType::AnimateTransform || type == ElementType::Set;
}

}  // namespace

ListenerHandle AddEventListener(Registry& registry, Entity target, std::string_view type,
                                EventCallback callback, const EventListenerOptions& options) {
  auto* all = registry.ctx().find<DocumentEventListeners>();
  if (all == nullptr) {
    all = &registry.ctx().emplace<DocumentEventListeners>();
  }
  const ListenerHandle handle{++all->lastId};
  EventListenersComponent& component =
      target != entt::null ? registry.get_or_emplace<EventListenersComponent>(target)
                           : all->document;
  component.listeners.push_back(std::make_shared<const EventListener>(
      EventListener{RcString(type), std::move(callback), options, handle}));
  return handle;
}

std::shared_ptr<const EventListener> TakeEventListener(Registry& registry, Entity target,
                                                       ListenerHandle handle) {
  EventListenersComponent* component = FindComponent(registry, target);
  if (component == nullptr) {
    return nullptr;
  }
  auto& listeners = component->listeners;
  const auto it =
      std::ranges::find(listeners, handle, [](const auto& listener) { return listener->handle; });
  if (it == listeners.end()) {
    return nullptr;
  }
  std::shared_ptr<const EventListener> result = std::move(*it);
  listeners.erase(it);
  ReleaseSpareCapacity(listeners);
  if (listeners.empty() && target != entt::null) {
    registry.remove<EventListenersComponent>(target);
  }
  return result;
}

bool HasEventListener(const Registry& registry, Entity target, ListenerHandle handle) {
  const EventListenersComponent* component = FindComponent(registry, target);
  return component != nullptr &&
         std::ranges::any_of(component->listeners,
                             [&](const auto& listener) { return listener->handle == handle; });
}

bool HasEventListener(const Registry& registry, Entity target, std::string_view type) {
  const EventListenersComponent* component = FindComponent(registry, target);
  const bool hasListener =
      component != nullptr && std::ranges::any_of(component->listeners, [&](const auto& listener) {
        return listener->type == type;
      });
  return hasListener || FindEventAttribute(registry, target, type);
}

std::optional<RcString> FindEventAttribute(const Registry& registry, Entity target,
                                           std::string_view type) {
  if (!registry.valid(target) || !HasScripts(registry)) {
    return std::nullopt;
  }
  const auto* attributes = registry.try_get<donner::components::AttributesComponent>(target);
  if (attributes == nullptr) {
    return std::nullopt;
  }
  // SPEC: SVG 2, section 15.8: `onbegin`, `onend`, and `onrepeat` apply only to animation elements.
  if (const std::string_view animationAttribute = AnimationEventAttribute(type);
      !animationAttribute.empty()) {
    return IsAnimationElement(registry, target) ? attributes->getAttribute(animationAttribute)
                                                : std::nullopt;
  }
  if (!HasEventAttribute(type)) {
    return std::nullopt;
  }
  const std::string name = "on" + std::string(type);
  return attributes->getAttribute(std::string_view(name));
}

std::vector<std::shared_ptr<const EventListener>> FindEventListeners(const Registry& registry,
                                                                     Entity target,
                                                                     std::string_view type,
                                                                     bool capture) {
  std::vector<std::shared_ptr<const EventListener>> result;
  if (const EventListenersComponent* component = FindComponent(registry, target)) {
    for (const auto& listener : component->listeners) {
      if (listener->options.capture == capture && listener->type == type) {
        result.push_back(listener);
      }
    }
  }
  return result;
}

bool HasEventListeners(const Registry& registry) {
  return registry.ctx().contains<DocumentEventListeners>() || HasScripts(registry);
}

std::vector<Entity> EventPath(const Registry& registry, Entity target) {
  std::vector<Entity> path;
  if (target == entt::null) {
    path.push_back(entt::null);
  }
  const Entity rootElement = registry.ctx().get<SVGDocumentContext>().rootEntity;
  for (Entity current = target; current != entt::null && registry.valid(current);) {
    if (registry.all_of<ElementTypeComponent>(current)) {
      path.push_back(current);
    }
    if (current == rootElement) {
      path.push_back(entt::null);
      break;
    }
    current = registry.get<donner::components::TreeComponent>(current).parent();
  }
  return path;
}

}  // namespace donner::svg::components
