#pragma once
/// @file

#include <cstdint>
#include <functional>
#include <ostream>

namespace donner::svg {

class DomEvent;

/**
 * Types of DOM events that can be dispatched through the SVG event system.
 *
 * @see https://www.w3.org/TR/uievents/
 */
enum class EventType : uint8_t {
  Click,       //!< A click (mousedown + mouseup on same element).
  DblClick,    //!< A double click.
  MouseDown,   //!< A mouse button was pressed.
  MouseUp,     //!< A mouse button was released.
  MouseMove,   //!< The mouse pointer moved.
  MouseEnter,  //!< The mouse entered the element (does not bubble).
  MouseLeave,  //!< The mouse left the element (does not bubble).
  MouseOver,   //!< The mouse is over the element (bubbles).
  MouseOut,    //!< The mouse moved out of the element (bubbles).
  Wheel,       //!< A wheel event (scroll).
};

/// Output stream operator for \ref EventType.
inline std::ostream& operator<<(std::ostream& os, EventType type) {
  switch (type) {
    case EventType::Click: return os << "click";
    case EventType::DblClick: return os << "dblclick";
    case EventType::MouseDown: return os << "mousedown";
    case EventType::MouseUp: return os << "mouseup";
    case EventType::MouseMove: return os << "mousemove";
    case EventType::MouseEnter: return os << "mouseenter";
    case EventType::MouseLeave: return os << "mouseleave";
    case EventType::MouseOver: return os << "mouseover";
    case EventType::MouseOut: return os << "mouseout";
    case EventType::Wheel: return os << "wheel";
  }
  return os << "unknown";
}

/// Returns true if the event type bubbles up the DOM tree.
inline bool eventBubbles(EventType type) {
  switch (type) {
    case EventType::MouseEnter:
    case EventType::MouseLeave: return false;
    default: return true;
  }
}

/// Options for \ref donner::svg::SVGElement::addEventListener, as in the DOM.
struct EventListenerOptions {
  bool capture = false;  //!< Run on the way down to the target instead of on the way back up.
  bool once = false;     //!< Remove the listener before its first call.
  bool passive = false;  //!< Ignore \ref donner::svg::DomEvent::preventDefault in this listener.
};

/// Identifies an event listener, so that it can be removed. Unique within a document.
struct ListenerHandle {
  std::uint64_t id = 0;  //!< Number of the listener, or 0 for none.

  /// Whether this identifies a listener.
  explicit operator bool() const { return id != 0; }
  /// Equality operator.
  friend bool operator==(const ListenerHandle& lhs, const ListenerHandle& rhs) = default;
};

/// Function that an event listener calls.
using EventCallback = std::function<void(DomEvent&)>;

}  // namespace donner::svg
