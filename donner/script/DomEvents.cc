#include "donner/script/DomEvents.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/RcString.h"
#include "donner/base/Vector2.h"
#include "donner/script/DomCall.h"
#include "donner/script/ScriptEvents.h"
#include "donner/svg/DomEvent.h"

namespace donner::script {

namespace {

using svg::DomPointerData;

/// Call the function of a listener. Returns its result, or an exception.
JSValue CallFunction(JSContext* context, JSValueConst callback, JSValueConst self,
                     JSValueConst event) {
  if (JS_IsFunction(context, callback)) {
    return JS_Call(context, callback, self, 1, &event);
  }
  const JSValue function = JS_GetPropertyStr(context, callback, "handleEvent");
  if (JS_IsException(function)) {
    return function;
  }
  const JSValue result = JS_IsFunction(context, function)
                             ? JS_Call(context, function, callback, 1, &event)
                             : JS_ThrowTypeError(context, "The listener has no handleEvent");
  JS_FreeValue(context, function);
  return result;
}

/**
 * Call a function while a script can use an event.
 *
 * @param context Context of the engine.
 * @param event The event.
 * @param function Gets the object that has the listener and the object of the event.
 * @return Result of \p function, or an exception.
 */
JSValue CallWithEvent(JSContext* context, svg::DomEvent& event,
                      const std::function<JSValue(JSValueConst, JSValueConst)>& function) {
  DomObjects& objects = DomObjects::Of(context);
  const JSValue object = objects.events().enter(context, objects, event);
  if (JS_IsException(object)) {
    return object;
  }
  const JSValue self = JS_DupValue(context, objects.events().find(object)->currentTarget);
  const JSValue result = function(self, object);
  objects.events().leave(context, object);
  JS_FreeValue(context, self);
  JS_FreeValue(context, object);
  return result;
}

/**
 * Call a listener of a script.
 *
 * @param context Context of the engine.
 * @param target Element that has the listener, or null for the document.
 * @param id Number of the listener.
 * @param event The event.
 * @return Whether there was no exception.
 */
bool CallListener(JSContext* context, Entity target, std::uint64_t id, svg::DomEvent& event) {
  DomObjects& objects = DomObjects::Of(context);
  std::vector<ScriptListener>* const listeners = objects.listeners(target);
  if (listeners == nullptr) {
    return true;
  }
  // INVARIANT: Another thread can have removed the listener while this one waited for the engine.
  const auto listener = std::ranges::find(*listeners, id, &ScriptListener::id);
  if (listener == listeners->end()) {
    return true;
  }
  const JSValue callback = JS_DupValue(context, listener->callback);
  if (listener->once) {
    objects.eraseListener(context, *listeners, listener);
  }

  const JSValue result = CallWithEvent(context, event, [&](JSValueConst self, JSValueConst object) {
    return CallFunction(context, callback, self, object);
  });
  JS_FreeValue(context, callback);
  const bool succeeded = !JS_IsException(result);
  JS_FreeValue(context, result);
  return succeeded;
}

/// Something that a script can add listeners to.
struct Target {
  std::optional<svg::SVGElement> element;  ///< Empty for the document.
  std::vector<ScriptListener>* listeners;  ///< See \ref DomObjects::listeners.
};

/// Get what a function was called on. If it has no listeners, throws and returns nothing.
std::optional<Target> ThisTarget(DomCall& call) {
  std::vector<ScriptListener>* const listeners =
      call.objects().listeners(call.context(), call.self());
  if (listeners == nullptr) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
    return std::nullopt;
  }
  return Target{call.objects().element(call.document(), call.self()), listeners};
}

/// Read a property of an object as a truth value. Returns false after an exception.
bool ReadFlag(JSContext* context, JSValueConst object, const char* name, bool& result) {
  const JSValue value = JS_GetPropertyStr(context, object, name);
  if (JS_IsException(value)) {
    return false;
  }
  result = JS_ToBool(context, value) == 1;
  JS_FreeValue(context, value);
  return true;
}

/// Arguments that `addEventListener` and `removeEventListener` share.
struct ListenerArguments {
  std::string type;
  JSValueConst callback;
  svg::EventListenerOptions options;
};

/// Read what identifies a listener. The other options keep their default values.
std::optional<ListenerArguments> ReadListenerArguments(DomCall& call) {
  std::optional<std::string> type = call.text(0);
  if (!type) {
    return std::nullopt;
  }
  ListenerArguments result{*std::move(type), call.argument(1), {}};
  const bool isEmpty = JS_IsNull(result.callback) || JS_IsUndefined(result.callback);
  if (!isEmpty && !JS_IsObject(result.callback)) {
    JS_ThrowTypeError(call.context(), "Argument 2 is not a function or an object");
    return std::nullopt;
  }
  const JSValueConst options = call.argument(2);
  if (!JS_IsObject(options)) {
    result.options.capture = JS_ToBool(call.context(), options) == 1;
    return result;
  }
  if (!ReadFlag(call.context(), options, "capture", result.options.capture)) {
    return std::nullopt;
  }
  return result;
}

/// Read the arguments of `addEventListener`.
std::optional<ListenerArguments> ReadNewListenerArguments(DomCall& call) {
  std::optional<ListenerArguments> result = ReadListenerArguments(call);
  const JSValueConst options = call.argument(2);
  if (result && JS_IsObject(options) &&
      (!ReadFlag(call.context(), options, "once", result->options.once) ||
       !ReadFlag(call.context(), options, "passive", result->options.passive))) {
    return std::nullopt;
  }
  return result;
}

/// Find a listener. \p type is a string of the engine.
std::vector<ScriptListener>::iterator FindListener(JSContext* context,
                                                   std::vector<ScriptListener>& listeners,
                                                   JSValueConst type,
                                                   const ListenerArguments& arguments) {
  return std::ranges::find_if(listeners, [&](const ScriptListener& listener) {
    return listener.capture == arguments.options.capture &&
           JS_IsStrictEqual(context, listener.callback, arguments.callback) &&
           JS_IsStrictEqual(context, listener.type, type);
  });
}

JSValue AddEventListener(DomCall& call) {
  std::optional<Target> target = ThisTarget(call);
  const std::optional<ListenerArguments> arguments =
      target ? ReadNewListenerArguments(call) : std::nullopt;
  if (!arguments) {
    return JS_EXCEPTION;
  }
  if (!JS_IsObject(arguments->callback)) {
    return JS_UNDEFINED;
  }
  JSContext* const context = call.context();
  const JSValue type = call.result(std::string_view(arguments->type));
  if (JS_IsException(type)) {
    return type;
  }
  // SPEC: https://dom.spec.whatwg.org/#add-an-event-listener, step 5: the same listener is added
  // only once.
  const bool exists =
      FindListener(context, *target->listeners, type, *arguments) != target->listeners->end();
  if (exists || !call.objects().reserveListener(context, call.document()) ||
      !call.objects().engine().countWritten(arguments->type.size())) {
    JS_FreeValue(context, type);
    return JS_UNDEFINED;
  }

  const Entity entity = target->element ? target->element->entity() : Entity(entt::null);
  const std::uint64_t id = call.objects().nextListenerId();
  // INVARIANT: The function must not own anything of the engine or the document. The document can
  // destroy it on any thread, and also after the engine is gone.
  svg::EventCallback callback = [link = call.objects().link(), entity, id](svg::DomEvent& event) {
    if (DomObjects* const objects = *link) {
      // INVARIANT: All listeners that one input reaches share the limits of one call, or a script
      // could work without end by adding listeners.
      objects->report(objects->engine().call(
          [entity, id, &event](JSContext* engineContext) {
            return CallListener(engineContext, entity, id, event);
          },
          event.input()));
    }
  };
  const svg::ListenerHandle handle =
      target->element ? target->element->addEventListener(arguments->type, std::move(callback),
                                                          arguments->options)
                      : call.document().addEventListener(arguments->type, std::move(callback),
                                                         arguments->options);
  call.objects().addListener(*target->listeners,
                             ScriptListener{.id = id,
                                            .type = type,
                                            .callback = JS_DupValue(context, arguments->callback),
                                            .capture = arguments->options.capture,
                                            .once = arguments->options.once,
                                            .handle = handle});
  return JS_UNDEFINED;
}

JSValue RemoveEventListener(DomCall& call) {
  std::optional<Target> target = ThisTarget(call);
  const std::optional<ListenerArguments> arguments =
      target ? ReadListenerArguments(call) : std::nullopt;
  if (!arguments) {
    return JS_EXCEPTION;
  }
  JSContext* const context = call.context();
  const JSValue type = call.result(std::string_view(arguments->type));
  if (JS_IsException(type)) {
    return type;
  }
  const auto listener = FindListener(context, *target->listeners, type, *arguments);
  JS_FreeValue(context, type);
  if (listener == target->listeners->end()) {
    return JS_UNDEFINED;
  }
  const svg::ListenerHandle handle = listener->handle;
  call.objects().eraseListener(context, *target->listeners, listener);
  if (target->element) {
    target->element->removeEventListener(handle);
  } else {
    call.document().removeEventListener(handle);
  }
  return JS_UNDEFINED;
}

/// Send the event of a script. Returns false after an exception.
bool Dispatch(DomCall& call, const Target& target, JSValueConst object, ScriptEvent& state) {
  JSContext* const context = call.context();
  std::size_t length = 0;
  const char* const type = JS_ToCStringLen(context, &length, state.type);
  if (type == nullptr) {
    return false;
  }
  // INVARIANT: The event exists only while it is sent, because it owns the document.
  svg::DomEvent event(std::string_view(type, length), {.bubbles = state.bubbles,
                                                       .cancelable = state.cancelable,
                                                       .pointer = state.pointer,
                                                       .relatedTarget = call.objects().element(
                                                           call.document(), state.relatedTarget)});
  JS_FreeCString(context, type);
  if (state.defaultPrevented()) {
    event.preventDefault();
  }
  if (state.isStopped) {
    event.stopPropagation();
  }
  if (state.isStoppedImmediately) {
    event.stopImmediatePropagation();
  }
  JS_FreeValue(context, std::exchange(state.target, JS_DupValue(context, call.self())));
  call.objects().events().attach(context, event, object);
  state.isTrusted = false;
  state.sent = event.status();
  const Expected<bool, DomError> result =
      target.element ? target.element->dispatchEvent(event) : call.document().dispatchEvent(event);
  // INVARIANT: A listener can have sent the event of the application that has the same object.
  state.sent = event.status();
  if (!result.has_value()) {
    call.fail(result.error());
    return false;
  }
  return true;
}

JSValue DispatchEvent(DomCall& call) {
  const std::optional<Target> target = ThisTarget(call);
  if (!target) {
    return JS_EXCEPTION;
  }
  ScriptEvent* const state = call.objects().events().find(call.argument(0));
  if (state == nullptr) {
    return JS_ThrowTypeError(call.context(), "Argument 1 is not an event");
  }
  if (call.objects().events().isDispatching(call.argument(0))) {
    return call.fail({DomErrorType::InvalidStateError, "The event is already being sent"});
  }
  const JSValue object = JS_DupValue(call.context(), call.argument(0));
  const bool succeeded = Dispatch(call, *target, object, *state);
  state->isStopped = false;
  state->isStoppedImmediately = false;
  const bool wasPrevented = state->defaultPrevented();
  JS_FreeValue(call.context(), object);
  return succeeded ? call.result(!wasPrevented) : JS_EXCEPTION;
}

/// Reads the settings of a new event. After the first exception, all functions do nothing.
class InitReader {
public:
  /// Constructor. \p settings is an object, or `undefined` or `null` for the default values.
  InitReader(DomCall& call, JSValueConst settings) : call_(call), settings_(settings) {
    if (!JS_IsObject(settings) && !JS_IsUndefined(settings) && !JS_IsNull(settings)) {
      JS_ThrowTypeError(call.context(), "Argument 2 is not an object");
      succeeded_ = false;
    }
  }

  /// Whether there was no exception.
  bool succeeded() const { return succeeded_; }

  /// Get a property, or `undefined`. The caller owns the result.
  JSValue get(const char* name) {
    if (!succeeded_ || !JS_IsObject(settings_)) {
      return JS_UNDEFINED;
    }
    const JSValue value = JS_GetPropertyStr(call_.context(), settings_, name);
    succeeded_ = !JS_IsException(value);
    return succeeded_ ? value : JS_UNDEFINED;
  }

  void read(const char* name, bool& result) {
    readWith(name, [&](JSValueConst value) {
      result = JS_ToBool(call_.context(), value) == 1;
      return true;
    });
  }

  void read(const char* name, int& result) {
    readWith(name,
             [&](JSValueConst value) { return JS_ToInt32(call_.context(), &result, value) == 0; });
  }

  void read(const char* name, double& result) {
    readWith(name, [&](JSValueConst value) {
      if (JS_ToFloat64(call_.context(), &result, value) != 0) {
        return false;
      }
      if (!std::isfinite(result)) {
        JS_ThrowTypeError(call_.context(), "%s is not a finite number", name);
        return false;
      }
      return true;
    });
  }

  void read(const char* name, RcString& result) {
    readWith(name, [&](JSValueConst value) {
      std::size_t length = 0;
      const char* const text = JS_ToCStringLen(call_.context(), &length, value);
      if (text == nullptr) {
        return false;
      }
      // INVARIANT: The C++ copy of this name is not part of the memory of the engine, so it has to
      // be short.
      result = RcString(std::string_view(text, std::min<std::size_t>(length, kMaximumNameLength)));
      JS_FreeCString(call_.context(), text);
      return true;
    });
  }

private:
  static constexpr std::size_t kMaximumNameLength = 64;

  void readWith(const char* name, const auto& convert) {
    const JSValue value = get(name);
    if (succeeded_ && !JS_IsUndefined(value)) {
      succeeded_ = convert(value);
    }
    JS_FreeValue(call_.context(), value);
  }

  DomCall& call_;
  JSValueConst settings_;
  bool succeeded_ = true;
};

/// Read the settings of a `MouseEvent` and the classes that are derived from it.
void ReadPointer(InitReader& reader, EventInterface eventInterface, ScriptEvent& event) {
  DomPointerData pointer{.pointerId = 0, .pointerType = "", .isPrimary = false};
  reader.read("clientX", pointer.clientPosition.x);
  reader.read("clientY", pointer.clientPosition.y);
  reader.read("button", pointer.button);
  reader.read("buttons", pointer.buttons);
  reader.read("ctrlKey", pointer.ctrlKey);
  reader.read("shiftKey", pointer.shiftKey);
  reader.read("altKey", pointer.altKey);
  reader.read("metaKey", pointer.metaKey);
  if (eventInterface == EventInterface::PointerEvent) {
    reader.read("pointerId", pointer.pointerId);
    reader.read("pointerType", pointer.pointerType);
    reader.read("isPrimary", pointer.isPrimary);
  }
  if (eventInterface == EventInterface::WheelEvent) {
    reader.read("deltaX", pointer.delta.x);
    reader.read("deltaY", pointer.delta.y);
  }
  event.pointer = pointer;
}

bool IsPointerInterface(EventInterface eventInterface) {
  return eventInterface == EventInterface::MouseEvent ||
         eventInterface == EventInterface::PointerEvent ||
         eventInterface == EventInterface::WheelEvent;
}

/// Read the settings of any event into \p event.
void ReadSettings(DomCall& call, InitReader& reader, EventInterface eventInterface,
                  ScriptEvent& event) {
  reader.read("bubbles", event.bubbles);
  reader.read("cancelable", event.cancelable);
  if (eventInterface == EventInterface::Event) {
    return;
  }
  if (eventInterface == EventInterface::CustomEvent) {
    const JSValue detail = reader.get("detail");
    event.detail = JS_IsUndefined(detail) ? JS_NULL : detail;
    return;
  }
  if (eventInterface == EventInterface::TimeEvent) {
    int detail = 0;
    reader.read("detail", detail);
    event.detail = JS_NewInt32(call.context(), detail);
    return;
  }
  int clickCount = 0;
  reader.read("detail", clickCount);
  event.detail = JS_NewInt32(call.context(), clickCount);
  if (IsPointerInterface(eventInterface)) {
    ReadPointer(reader, eventInterface, event);
    event.pointer->detail = clickCount;
  }
  if (IsPointerInterface(eventInterface) || eventInterface == EventInterface::FocusEvent) {
    const JSValue related = reader.get("relatedTarget");
    if (call.objects().element(call.document(), related)) {
      event.relatedTarget = JS_DupValue(call.context(), related);
    }
    JS_FreeValue(call.context(), related);
  }
}

/// Constructor of all classes of events. `this` is the class to create.
JSValue ConstructEvent(DomCall& call) {
  JSContext* const context = call.context();
  const auto eventInterface = static_cast<EventInterface>(call.functionIndex());
  if (call.argumentCount() == 0) {
    return JS_ThrowTypeError(context, "1 argument required, but only 0 present");
  }
  std::optional<std::string> type = call.text(0);
  if (!type) {
    return JS_EXCEPTION;
  }
  const JSValue prototype = JS_GetPropertyStr(context, call.self(), "prototype");
  if (JS_IsException(prototype)) {
    return prototype;
  }
  const JSValue object =
      call.objects().events().create(context, prototype, call.result(std::string_view(*type)));
  JS_FreeValue(context, prototype);
  if (JS_IsException(object)) {
    return object;
  }
  InitReader reader(call, call.argument(1));
  ReadSettings(call, reader, eventInterface, *call.objects().events().find(object));
  if (!reader.succeeded()) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return object;
}

/// Get the event that a function was called on. If there is none, throws and returns null.
ScriptEvent* ThisEvent(DomCall& call) {
  ScriptEvent* const event = call.objects().events().find(call.self());
  if (event == nullptr) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return event;
}

template <JSValue ScriptEvent::* kValue>
JSValue GetValue(DomCall& call) {
  const ScriptEvent* const event = ThisEvent(call);
  return event != nullptr ? JS_DupValue(call.context(), event->*kValue) : JS_EXCEPTION;
}

template <bool ScriptEvent::* kValue>
JSValue GetFlag(DomCall& call) {
  const ScriptEvent* const event = ThisEvent(call);
  return event != nullptr ? call.result(event->*kValue) : JS_EXCEPTION;
}

JSValue GetEventPhase(DomCall& call) {
  const ScriptEvent* const event = ThisEvent(call);
  return event != nullptr ? JS_NewInt32(call.context(), static_cast<int>(event->phase))
                          : JS_EXCEPTION;
}

JSValue PreventDefault(DomCall& call) {
  ScriptEvent* const event = ThisEvent(call);
  if (event == nullptr) {
    return JS_EXCEPTION;
  }
  if (event->live != nullptr) {
    event->live->preventDefault();
  } else {
    event->wasPrevented = event->wasPrevented || event->cancelable;
  }
  return JS_UNDEFINED;
}

JSValue GetDefaultPrevented(DomCall& call) {
  const ScriptEvent* const event = ThisEvent(call);
  return event != nullptr ? call.result(event->defaultPrevented()) : JS_EXCEPTION;
}

JSValue StopPropagation(DomCall& call) {
  ScriptEvent* const event = ThisEvent(call);
  if (event == nullptr) {
    return JS_EXCEPTION;
  }
  if (event->live != nullptr) {
    event->live->stopPropagation();
  } else {
    event->isStopped = true;
  }
  return JS_UNDEFINED;
}

JSValue StopImmediatePropagation(DomCall& call) {
  ScriptEvent* const event = ThisEvent(call);
  if (event == nullptr) {
    return JS_EXCEPTION;
  }
  if (event->live != nullptr) {
    event->live->stopImmediatePropagation();
  } else {
    event->isStoppedImmediately = true;
  }
  return JS_UNDEFINED;
}

/// Get the state of the pointer of the event that a function was called on. If there is none,
/// throws and returns null.
const DomPointerData* ThisPointer(DomCall& call) {
  const ScriptEvent* const event = ThisEvent(call);
  if (event == nullptr) {
    return nullptr;
  }
  if (!event->pointer) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
    return nullptr;
  }
  return &*event->pointer;
}

template <int DomPointerData::* kValue>
JSValue GetPointerNumber(DomCall& call) {
  const DomPointerData* const pointer = ThisPointer(call);
  return pointer != nullptr ? JS_NewInt32(call.context(), pointer->*kValue) : JS_EXCEPTION;
}

template <bool DomPointerData::* kValue>
JSValue GetPointerFlag(DomCall& call) {
  const DomPointerData* const pointer = ThisPointer(call);
  return pointer != nullptr ? call.result(pointer->*kValue) : JS_EXCEPTION;
}

template <Vector2d DomPointerData::* kVector, double Vector2d::* kValue>
JSValue GetPointerCoordinate(DomCall& call) {
  const DomPointerData* const pointer = ThisPointer(call);
  return pointer != nullptr ? JS_NewFloat64(call.context(), pointer->*kVector.*kValue)
                            : JS_EXCEPTION;
}

JSValue GetPointerType(DomCall& call) {
  const DomPointerData* const pointer = ThisPointer(call);
  return pointer != nullptr ? call.result(std::string_view(pointer->pointerType)) : JS_EXCEPTION;
}

/// `deltaMode`: distances are always in pixels.
JSValue GetDeltaMode(DomCall& call) {
  return ThisPointer(call) != nullptr ? JS_NewInt32(call.context(), 0) : JS_EXCEPTION;
}

/// `TimeEvent.view`: documents have no `WindowProxy`.
JSValue GetNullView(DomCall& call) {
  return ThisEvent(call) != nullptr ? JS_NULL : JS_EXCEPTION;
}

constexpr auto kGetX = &GetPointerCoordinate<&DomPointerData::clientPosition, &Vector2d::x>;
constexpr auto kGetY = &GetPointerCoordinate<&DomPointerData::clientPosition, &Vector2d::y>;

constexpr Member kEventTargetMembers[] = {
    Method<&AddEventListener, 2>("addEventListener"),
    Method<&RemoveEventListener, 2>("removeEventListener"),
    Method<&DispatchEvent, 1>("dispatchEvent"),
};

constexpr Member kEventMembers[] = {
    Property<&GetValue<&ScriptEvent::type>>("type"),
    Property<&GetValue<&ScriptEvent::target>>("target"),
    Property<&GetValue<&ScriptEvent::currentTarget>>("currentTarget"),
    Property<&GetEventPhase>("eventPhase"),
    Property<&GetFlag<&ScriptEvent::bubbles>>("bubbles"),
    Property<&GetFlag<&ScriptEvent::cancelable>>("cancelable"),
    Property<&GetDefaultPrevented>("defaultPrevented"),
    Property<&GetFlag<&ScriptEvent::isTrusted>>("isTrusted"),
    Method<&PreventDefault, 0>("preventDefault"),
    Method<&StopPropagation, 0>("stopPropagation"),
    Method<&StopImmediatePropagation, 0>("stopImmediatePropagation"),
};

constexpr Member kDetailMembers[] = {
    Property<&GetValue<&ScriptEvent::detail>>("detail"),
};

constexpr Member kTimeEventMembers[] = {
    Property<&GetValue<&ScriptEvent::detail>>("detail"),
    Property<&GetNullView>("view"),
};

constexpr Member kRelatedTargetMembers[] = {
    Property<&GetValue<&ScriptEvent::relatedTarget>>("relatedTarget"),
};

constexpr Member kMouseMembers[] = {
    Property<kGetX>("clientX"),
    Property<kGetY>("clientY"),
    Property<kGetX>("x"),
    Property<kGetY>("y"),
    Property<kGetX>("pageX"),
    Property<kGetY>("pageY"),
    Property<&GetPointerNumber<&DomPointerData::button>>("button"),
    Property<&GetPointerNumber<&DomPointerData::buttons>>("buttons"),
    Property<&GetPointerFlag<&DomPointerData::ctrlKey>>("ctrlKey"),
    Property<&GetPointerFlag<&DomPointerData::shiftKey>>("shiftKey"),
    Property<&GetPointerFlag<&DomPointerData::altKey>>("altKey"),
    Property<&GetPointerFlag<&DomPointerData::metaKey>>("metaKey"),
};

constexpr Member kPointerMembers[] = {
    Property<&GetPointerNumber<&DomPointerData::pointerId>>("pointerId"),
    Property<&GetPointerType>("pointerType"),
    Property<&GetPointerFlag<&DomPointerData::isPrimary>>("isPrimary"),
};

constexpr Member kWheelMembers[] = {
    Property<&GetPointerCoordinate<&DomPointerData::delta, &Vector2d::x>>("deltaX"),
    Property<&GetPointerCoordinate<&DomPointerData::delta, &Vector2d::y>>("deltaY"),
    Property<&GetDeltaMode>("deltaMode"),
};

/// Add a class of events. Returns the prototype, which \ref ScriptEvents owns.
JSValue AddEventClass(ClassBuilder& builder, EventInterface eventInterface, const char* name,
                      JSValueConst parent, std::span<const Member> members) {
  const JSValue prototype = builder.addClass(name, parent, &DomCall::InvokeIndexed<&ConstructEvent>,
                                             static_cast<int>(eventInterface));
  builder.addMembers(prototype, members);
  DomObjects::Of(builder.context()).events().setPrototype(eventInterface, prototype);
  return prototype;
}

/**
 * Compile the text of an event attribute.
 *
 * @param context Context of the engine.
 * @param element Object of the element that has the attribute.
 * @param code The text.
 * @return A function with the event as its first and second parameter, or an exception.
 */
JSValue CompileEventAttribute(JSContext* context, JSValueConst element, std::string_view code) {
  // SPEC: HTML, "getting the current value of the event handler": a name stands for a property of
  // the element, then of the document, and then for a global variable. SVG 2, section 15.8 (Event
  // attributes), names the event `evt`, and HTML names it `event`.
  // Text such as `}(f());{` can leave the inner function, but it runs with the same rights and
  // limits as the rest.
  const std::string text =
      "with(arguments[0])with(this){return function(evt,event){" + std::string(code) + "\n}}";
  const DomObjects& objects = DomObjects::Of(context);
  JSValue argument = JS_NewStringLen(context, text.data(), text.size());
  const JSValue outer = JS_CallConstructor(context, objects.functionConstructor(), 1, &argument);
  JS_FreeValue(context, argument);
  if (JS_IsException(outer)) {
    return outer;
  }
  JSValue document = objects.documentObject(context);
  const JSValue function = JS_Call(context, outer, element, 1, &document);
  JS_FreeValue(context, document);
  JS_FreeValue(context, outer);
  return function;
}

}  // namespace

void AddEventFunctions(ClassBuilder& builder, JSValueConst eventTarget) {
  builder.addMembers(eventTarget, kEventTargetMembers);
  const JSValue event =
      AddEventClass(builder, EventInterface::Event, "Event", JS_NULL, kEventMembers);
  AddEventClass(builder, EventInterface::CustomEvent, "CustomEvent", event, kDetailMembers);
  const JSValue uiEvent =
      AddEventClass(builder, EventInterface::UIEvent, "UIEvent", event, kDetailMembers);
  const JSValue mouseEvent =
      AddEventClass(builder, EventInterface::MouseEvent, "MouseEvent", uiEvent, kMouseMembers);
  builder.addMembers(mouseEvent, kRelatedTargetMembers);
  AddEventClass(builder, EventInterface::PointerEvent, "PointerEvent", mouseEvent, kPointerMembers);
  AddEventClass(builder, EventInterface::WheelEvent, "WheelEvent", mouseEvent, kWheelMembers);
  AddEventClass(builder, EventInterface::FocusEvent, "FocusEvent", uiEvent, kRelatedTargetMembers);
  AddEventClass(builder, EventInterface::TimeEvent, "TimeEvent", event, kTimeEventMembers);
}

bool RunEventAttribute(JSContext* context, svg::DomEvent& event, std::string_view code) {
  const JSValue result = CallWithEvent(context, event, [&](JSValueConst self, JSValueConst object) {
    const JSValue function = CompileEventAttribute(context, self, code);
    if (JS_IsException(function)) {
      return function;
    }
    JSValueConst arguments[] = {object, object};
    const JSValue value = JS_Call(context, function, self, std::size(arguments), arguments);
    JS_FreeValue(context, function);
    return value;
  });
  // SPEC: HTML, "the event handler processing algorithm": false cancels the event.
  if (JS_IsBool(result) && JS_ToBool(context, result) == 0) {
    event.preventDefault();
  }
  const bool succeeded = !JS_IsException(result);
  JS_FreeValue(context, result);
  return succeeded;
}

}  // namespace donner::script
