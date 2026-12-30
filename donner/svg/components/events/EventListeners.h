#pragma once
/// @file

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/svg/core/Event.h"

namespace donner::svg::components {

/// A listener that was added to an element or to the document.
struct EventListener {
  RcString type;                 ///< Name of the events to listen for.
  EventCallback callback;        ///< Function to call.
  EventListenerOptions options;  ///< When and how to call it.
  ListenerHandle handle;         ///< Identifies this listener in the document.
};

/// The listeners of one element or of the document, in the order in which they were added.
struct EventListenersComponent {
  /// Shared with a dispatch that is running, so that a listener can remove itself.
  std::vector<std::shared_ptr<const EventListener>> listeners;
};

/// The listeners of the document itself, and the last number that was given to a listener. Stored
/// in the context of the registry.
struct DocumentEventListeners {
  EventListenersComponent document;  ///< Listeners of the document.
  std::uint64_t lastId = 0;          ///< Last \ref ListenerHandle::id that was used.
};

/**
 * Add a listener after the existing ones.
 *
 * @param registry Registry of the document.
 * @param target Element to listen on, or null for the document.
 * @param type Name of the events to listen for.
 * @param callback Function to call.
 * @param options When and how to call it.
 * @return Identifies the listener.
 */
ListenerHandle AddEventListener(Registry& registry, Entity target, std::string_view type,
                                EventCallback callback, const EventListenerOptions& options);

/**
 * Remove a listener. Let the result go only after the access to the document ends: destroying the
 * callback runs code of the application.
 *
 * @param registry Registry of the document.
 * @param target Element that has the listener, or null for the document.
 * @param handle Listener to remove.
 * @return The listener, or null if \p target does not have it.
 */
std::shared_ptr<const EventListener> TakeEventListener(Registry& registry, Entity target,
                                                       ListenerHandle handle);

/**
 * Whether \p target still has a listener.
 *
 * @param registry Registry of the document.
 * @param target Element, or null for the document.
 * @param handle Listener to look for.
 */
bool HasEventListener(const Registry& registry, Entity target, ListenerHandle handle);

/**
 * Whether \p target has a listener or an event attribute for an event.
 *
 * @param registry Registry of the document.
 * @param target Element, or null for the document.
 * @param type Name of the event.
 */
bool HasEventListener(const Registry& registry, Entity target, std::string_view type);

/**
 * Get the text of the event attribute for an event, such as `onclick` for `click`. Only documents
 * that run scripts have event attributes.
 *
 * @param registry Registry of the document.
 * @param target Element, or null for the document.
 * @param type Name of the event.
 * @return The text, or `std::nullopt` if there is no such attribute.
 */
std::optional<RcString> FindEventAttribute(const Registry& registry, Entity target,
                                           std::string_view type);

/**
 * Get the listeners of \p target for one part of a dispatch.
 *
 * @param registry Registry of the document.
 * @param target Element, or null for the document.
 * @param type Name of the event.
 * @param capture Whether to get the capturing listeners or the others.
 */
std::vector<std::shared_ptr<const EventListener>> FindEventListeners(const Registry& registry,
                                                                     Entity target,
                                                                     std::string_view type,
                                                                     bool capture);

/// Return whether the document or one of its elements may have an event listener. It may also be an
/// attribute of an element, if the document has scripts.
bool HasEventListeners(const Registry& registry);

/**
 * Get the elements that an event reaches, from \p target up to the root of its tree. If that is the
 * root element of the document, the document follows as null.
 *
 * @param registry Registry of the document.
 * @param target Element that the event is sent to, or null for the document.
 */
std::vector<Entity> EventPath(const Registry& registry, Entity target);

}  // namespace donner::svg::components
