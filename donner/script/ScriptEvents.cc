#include "donner/script/ScriptEvents.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "donner/script/DomObjects.h"

namespace donner::script {

namespace {

/// The values that an event owns.
std::array<JSValue*, 5> OwnedValues(ScriptEvent& event) {
  return {&event.type, &event.target, &event.currentTarget, &event.relatedTarget, &event.detail};
}

/// Replace a value that an event owns. Takes ownership of \p value. Returns false if it is an
/// exception.
bool Replace(JSContext* context, JSValue& slot, JSValue value) {
  if (JS_IsException(value)) {
    return false;
  }
  JS_FreeValue(context, std::exchange(slot, value));
  return true;
}

/// Find the class of an event that the application sends.
EventInterface InterfaceOf(const svg::DomEvent& event) {
  const std::string_view type(event.type());
  if (!event.pointer()) {
    if (event.timeDetail().has_value()) {
      return EventInterface::TimeEvent;
    }
    return type.starts_with("focus") || type == "blur" ? EventInterface::FocusEvent
                                                       : EventInterface::Event;
  }
  if (type == "wheel") {
    return EventInterface::WheelEvent;
  }
  // SPEC: Pointer Events 3, section 4.3: `click`, `auxclick` and `contextmenu` are pointer events.
  const bool isPointerEvent =
      type.starts_with("pointer") || type == "click" || type == "auxclick" || type == "contextmenu";
  return isPointerEvent ? EventInterface::PointerEvent : EventInterface::MouseEvent;
}

/// Initial `detail` property for an event dispatched by the application.
JSValue InitialDetail(JSContext* context, const svg::DomEvent& event) {
  if (event.timeDetail()) {
    return JS_NewInt64(context, *event.timeDetail());
  }
  return JS_NewInt32(context, event.pointer() ? event.pointer()->detail : 0);
}

}  // namespace

bool ScriptEvents::start(JSContext* context) {
  JSRuntime* const runtime = JS_GetRuntime(context);
  static constexpr JSClassDef kClass = {
      .class_name = "Event",
      .finalizer = &ScriptEvents::Finalize,
      .gc_mark = &ScriptEvents::Mark,
  };
  JS_SetRuntimeOpaque(runtime, this);
  JS_NewClassID(runtime, &class_);
  return JS_NewClass(runtime, class_, &kClass) == 0;
}

JSValue ScriptEvents::create(JSContext* context, JSValueConst prototype, JSValue type) {
  const JSValue object =
      JS_IsException(type) ? type : JS_NewObjectProtoClass(context, prototype, class_);
  if (JS_IsException(object)) {
    JS_FreeValue(context, type);
    return object;
  }
  auto event = std::make_unique<ScriptEvent>();
  event->type = type;
  JS_SetOpaque(object, event.get());
  events_.emplace(event.get(), std::move(event));
  return object;
}

void ScriptEvents::attach(JSContext* context, svg::DomEvent& event, JSValueConst object) {
  sweep(context);
  attached_.push_back({event.status(), JS_DupValue(context, object)});
}

JSValue ScriptEvents::enter(JSContext* context, DomObjects& objects, svg::DomEvent& event) {
  JSValue object = JS_UNDEFINED;
  for (const Attached& attached : attached_) {
    if (attached.status == event.status()) {
      object = JS_DupValue(context, attached.object);
    }
  }
  if (JS_IsUndefined(object)) {
    const std::string_view type(event.type());
    object = create(context, prototypes_[static_cast<std::size_t>(InterfaceOf(event))],
                    JS_NewStringLen(context, type.data(), type.size()));
    if (JS_IsException(object)) {
      return object;
    }
    attach(context, event, object);
    ScriptEvent& created = *find(object);
    created.isTrusted = true;
    created.bubbles = event.bubbles();
    created.cancelable = event.cancelable();
    created.pointer = event.pointer();
    created.detail = InitialDetail(context, event);
  }

  ScriptEvent& state = *find(object);
  const auto wrapOrNull = [&](const std::optional<svg::SVGElement>& element) {
    return element ? objects.wrap(context, *element) : JS_NULL;
  };
  const auto wrapOrDocument = [&](const std::optional<svg::SVGElement>& element) {
    return element ? objects.wrap(context, *element) : objects.documentObject(context);
  };
  if (!Replace(context, state.target, wrapOrDocument(event.target())) ||
      !Replace(context, state.currentTarget, wrapOrDocument(event.currentTarget())) ||
      !Replace(context, state.relatedTarget, wrapOrNull(event.relatedTarget()))) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  state.live = &event;
  state.sent = event.status();
  state.phase = event.eventPhase();
  return object;
}

void ScriptEvents::leave(JSContext* context, JSValueConst object) {
  ScriptEvent& state = *find(object);
  state.live = nullptr;
  state.phase = svg::DomEvent::Phase::None;
  JS_FreeValue(context, std::exchange(state.currentTarget, JS_NULL));
}

bool ScriptEvents::isDispatching(JSValueConst object) const {
  // INVARIANT: An object can belong to more than one event, because a script can send the object of
  // an event that the application then sends again.
  return std::ranges::any_of(attached_, [object](const Attached& attached) {
    return attached.status->isDispatching &&
           JS_VALUE_GET_PTR(attached.object) == JS_VALUE_GET_PTR(object);
  });
}

void ScriptEvents::sweep(JSContext* context) {
  std::erase_if(attached_, [context](const Attached& attached) {
    if (!attached.status->hasEnded) {
      return false;
    }
    JS_FreeValue(context, attached.object);
    return true;
  });
}

void ScriptEvents::releaseAll() {
  attached_.clear();
  events_.clear();
}

void ScriptEvents::Finalize(JSRuntime* runtime, JSValueConst value) {
  JSClassID classId = 0;
  auto* event = static_cast<ScriptEvent*>(JS_GetAnyOpaque(value, &classId));
  if (event == nullptr) {
    return;
  }
  for (const JSValue* owned : OwnedValues(*event)) {
    JS_FreeValueRT(runtime, *owned);
  }
  static_cast<ScriptEvents*>(JS_GetRuntimeOpaque(runtime))->events_.erase(event);
}

void ScriptEvents::Mark(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark) {
  JSClassID classId = 0;
  if (auto* event = static_cast<ScriptEvent*>(JS_GetAnyOpaque(value, &classId))) {
    for (const JSValue* owned : OwnedValues(*event)) {
      JS_MarkValue(runtime, *owned, mark);
    }
  }
}

}  // namespace donner::script
