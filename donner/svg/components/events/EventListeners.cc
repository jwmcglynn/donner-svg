#include "donner/svg/components/events/EventListeners.h"

#include <algorithm>
#include <utility>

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
  return component != nullptr &&
         std::ranges::any_of(component->listeners,
                             [&](const auto& listener) { return listener->type == type; });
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

std::vector<Entity> EventPath(const Registry& registry, Entity target, std::string_view type) {
  if (!registry.ctx().contains<DocumentEventListeners>()) {
    return {};
  }

  std::vector<Entity> path;
  bool hasListener = false;
  const auto add = [&](Entity entity) {
    path.push_back(entity);
    hasListener = hasListener || HasEventListener(registry, entity, type);
  };

  if (target == entt::null) {
    add(entt::null);
  }
  const Entity rootElement = registry.ctx().get<SVGDocumentContext>().rootEntity;
  for (Entity current = target; current != entt::null && registry.valid(current);) {
    if (registry.all_of<ElementTypeComponent>(current)) {
      add(current);
    }
    if (current == rootElement) {
      add(entt::null);
      break;
    }
    current = registry.get<donner::components::TreeComponent>(current).parent();
  }
  return hasListener ? path : std::vector<Entity>();
}

}  // namespace donner::svg::components
