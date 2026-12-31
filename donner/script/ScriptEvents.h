#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "donner/script/QuickJsSymbols.h"
#include "donner/svg/DomEvent.h"
#include "quickjs.h"

namespace donner::script {

class DomObjects;

/// The classes of events that scripts can use.
enum class EventInterface : std::uint8_t {
  Event,
  CustomEvent,
  UIEvent,
  MouseEvent,
  PointerEvent,
  WheelEvent,
  FocusEvent,
  TimeEvent,
};

/// Number of values of \ref EventInterface.
inline constexpr std::size_t kEventInterfaceCount = 8;

/// What the object of an event shows. It never owns the document, unlike a \ref svg::DomEvent.
struct ScriptEvent {
  /// The event while one of its listeners is a script that runs, or null.
  svg::DomEvent* live = nullptr;

  JSValue type = JS_UNDEFINED;        ///< Name, as a string of the engine. Owned.
  JSValue target = JS_NULL;           ///< Value of `target`. Owned.
  JSValue currentTarget = JS_NULL;    ///< Value of `currentTarget`. Owned.
  JSValue relatedTarget = JS_NULL;    ///< Value of `relatedTarget`. Owned.
  JSValue detail = JS_NULL;           ///< Value of `detail`. Owned.
  bool bubbles = false;               ///< Value of `bubbles`.
  bool cancelable = false;            ///< Value of `cancelable`.
  bool wasPrevented = false;          ///< Whether it was prevented while no listener ran.
  bool isTrusted = false;             ///< Whether the event comes from the application.
  bool isStopped = false;             ///< Whether `stopPropagation` was called before it was sent.
  bool isStoppedImmediately = false;  ///< Same for `stopImmediatePropagation`.
  svg::DomEvent::Phase phase = svg::DomEvent::Phase::None;  ///< Value of `eventPhase`.
  /// Status of the event that was sent last. It can change while no script runs. Null if this one
  /// was not yet sent.
  std::shared_ptr<const svg::DomEvent::Status> sent;
  std::optional<svg::DomPointerData> pointer;  ///< State of the pointer, if any.

  /// Value of `defaultPrevented`.
  bool defaultPrevented() const {
    return wasPrevented || (sent != nullptr && sent->defaultPrevented);
  }
};

/**
 * The JavaScript objects of events.
 *
 * All listeners of an event get the same object, so that a script can leave a note on it for the
 * next listener. A script can also keep the object after the event.
 */
class ScriptEvents {
public:
  /// Constructor. \ref start has to be called before all other functions.
  ScriptEvents() = default;

  ScriptEvents(const ScriptEvents&) = delete;
  ScriptEvents& operator=(const ScriptEvents&) = delete;

  /// Register the class of the objects. Returns whether there was enough memory.
  bool start(JSContext* context);

  /// Set the prototype of the objects for an interface. Takes ownership of \p prototype.
  void setPrototype(EventInterface eventInterface, JSValue prototype) {
    prototypes_[static_cast<std::size_t>(eventInterface)] = prototype;
  }

  /// Get the event of an object, or null if \p value is something else.
  ScriptEvent* find(JSValueConst value) const {
    return static_cast<ScriptEvent*>(JS_GetOpaque(value, class_));
  }

  /**
   * Create an object.
   *
   * @param context Context of the engine.
   * @param prototype Prototype of the object.
   * @param type Name of the event. Takes ownership.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue create(JSContext* context, JSValueConst prototype, JSValue type);

  /**
   * Use an existing object for an event until the event is deleted.
   *
   * @param context Context of the engine.
   * @param event The event.
   * @param object The object.
   */
  void attach(JSContext* context, svg::DomEvent& event, JSValueConst object);

  /**
   * Get the object of an event for a listener that is about to run, and bring it up to date.
   *
   * @param context Context of the engine.
   * @param objects Objects of the elements.
   * @param event The event.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue enter(JSContext* context, DomObjects& objects, svg::DomEvent& event);

  /// Record that a listener returned. The object does not use the event any more.
  void leave(JSContext* context, JSValueConst object);

  /// Whether an event that \p object belongs to is being sent, by a script or by the application.
  bool isDispatching(JSValueConst object) const;

  /// Release the objects of events that were deleted.
  void sweep(JSContext* context);

  /// Forget all events after the engine freed all objects.
  void releaseAll();

private:
  /// The object of an event that exists.
  struct Attached {
    std::shared_ptr<const svg::DomEvent::Status> status;  ///< Status of the event.
    JSValue object;                                       ///< Owned.
  };

  static void Finalize(JSRuntime* runtime, JSValueConst value);
  static void Mark(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark);

  JSClassID class_ = 0;
  /// Owned by the engine until it ends, by \ref EventInterface.
  std::array<JSValue, kEventInterfaceCount> prototypes_ = {};
  std::vector<Attached> attached_;
  /// INVARIANT: The events are owned here and not by the engine, because it does not call the
  /// finalizers when it ends.
  std::unordered_map<const ScriptEvent*, std::unique_ptr<ScriptEvent>> events_;
};

}  // namespace donner::script
