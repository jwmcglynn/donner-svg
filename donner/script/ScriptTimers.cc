#include "donner/script/ScriptTimers.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <string>

#include "donner/script/ClassBuilder.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/script/ScriptEngine.h"

namespace donner::script {

namespace {

using Milliseconds = std::chrono::duration<double, std::milli>;

/// Get the elements of an array that no script can reach. The caller owns them.
std::vector<JSValue> ElementsOf(JSContext* context, JSValueConst array) {
  std::int64_t length = 0;
  std::vector<JSValue> result;
  if (JS_GetLength(context, array, &length) == 0) {
    for (std::int64_t i = 0; i < length; ++i) {
      result.push_back(JS_GetPropertyInt64(context, array, i));
    }
  }
  return result;
}

/// Run the callback of a timer. Returns whether there was no exception.
bool RunCallback(JSContext* context, DomObjects& objects, TimerKind kind, JSValueConst callback,
                 JSValueConst arguments) {
  if (JS_IsString(callback)) {
    std::size_t length = 0;
    const char* const code = JS_ToCStringLen(context, &length, callback);
    if (code == nullptr) {
      return false;
    }
    objects.report(objects.engine().run({.code = {code, length}}));
    JS_FreeCString(context, code);
    return true;
  }
  std::vector<JSValue> values = ElementsOf(context, arguments);
  // SPEC: HTML, "timer initialization steps": `this` is the global object. "Run the animation frame
  // callbacks" gives no value for it.
  const JSValue self =
      kind == TimerKind::AnimationFrame ? JS_UNDEFINED : JS_GetGlobalObject(context);
  const JSValue result =
      JS_Call(context, callback, self, static_cast<int>(values.size()), values.data());
  JS_FreeValue(context, self);
  for (const JSValue& value : values) {
    JS_FreeValue(context, value);
  }
  const bool succeeded = !JS_IsException(result);
  JS_FreeValue(context, result);
  return succeeded;
}

/// `setTimeout`, `setInterval` and `requestAnimationFrame`, by \ref TimerKind.
template <TimerKind kKind>
JSValue AddTimer(DomCall& call) {
  JSContext* const context = call.context();
  const bool isAnimationFrame = kKind == TimerKind::AnimationFrame;
  const JSValueConst callback = call.argument(0);
  const bool isFunction = JS_IsFunction(context, callback);
  if (isAnimationFrame && !isFunction) {
    return JS_ThrowTypeError(context, "Argument 1 is not a function");
  }
  std::int32_t delay = 0;
  if (!isAnimationFrame && JS_ToInt32(context, &delay, call.argument(1)) != 0) {
    return JS_EXCEPTION;
  }

  const JSValue code = isFunction ? JS_DupValue(context, callback) : JS_ToString(context, callback);
  if (JS_IsException(code)) {
    return code;
  }
  std::vector<JSValue> values;
  for (std::size_t i = 2; !isAnimationFrame && i < call.argumentCount(); ++i) {
    values.push_back(JS_DupValue(context, call.argument(i)));
  }
  const JSValue arguments =
      JS_NewArrayFrom(context, static_cast<int>(values.size()), values.data());
  if (JS_IsException(arguments)) {
    JS_FreeValue(context, code);
    return arguments;
  }

  ScriptTimers& timers = call.objects().timers();
  if (timers.size() >= call.objects().engine().limits().timers) {
    call.objects().engine().reachLimit(ScriptErrorType::TimerLimit);
    JS_FreeValue(context, code);
    JS_FreeValue(context, arguments);
    return DomCall::limitReached();
  }
  return JS_NewInt64(
      context, timers.add(kKind, code, arguments, std::chrono::milliseconds(std::max(delay, 0))));
}

/// `clearTimeout`, which is the same as `clearInterval`, and `cancelAnimationFrame`.
template <bool kIsAnimationFrame>
JSValue RemoveTimer(DomCall& call) {
  std::int64_t id = 0;
  if (JS_ToInt64(call.context(), &id, call.argument(0)) != 0) {
    return JS_EXCEPTION;
  }
  call.objects().timers().remove(call.context(), kIsAnimationFrame, id);
  return JS_UNDEFINED;
}

/// `performance.now`.
JSValue GetNow(DomCall& call) {
  return JS_NewFloat64(call.context(), Milliseconds(call.objects().timers().now()).count());
}

constexpr Member kGlobalMembers[] = {
    Method<&AddTimer<TimerKind::Timeout>, 1>("setTimeout"),
    Method<&AddTimer<TimerKind::Interval>, 1>("setInterval"),
    Method<&RemoveTimer<false>, 0>("clearTimeout"),
    Method<&RemoveTimer<false>, 0>("clearInterval"),
    Method<&AddTimer<TimerKind::AnimationFrame>, 1>("requestAnimationFrame"),
    Method<&RemoveTimer<true>, 1>("cancelAnimationFrame"),
};

constexpr Member kPerformanceMembers[] = {
    Method<&GetNow, 0>("now"),
};

}  // namespace

std::int64_t ScriptTimers::add(TimerKind kind, JSValue callback, JSValue arguments,
                               ScriptTime delay) {
  timers_.push_back({++lastId_, kind, callback, arguments, now_ + delay, delay});
  return lastId_;
}

std::vector<ScriptTimers::Timer>::iterator ScriptTimers::find(std::int64_t id) {
  return std::ranges::find(timers_, id, &Timer::id);
}

void ScriptTimers::remove(JSContext* context, bool isAnimationFrame, std::int64_t id) {
  const auto timer = find(id);
  if (timer == timers_.end() || (timer->kind == TimerKind::AnimationFrame) != isAnimationFrame) {
    return;
  }
  const Timer removed = *timer;
  timers_.erase(timer);
  JS_FreeValue(context, removed.callback);
  JS_FreeValue(context, removed.arguments);
}

std::vector<std::int64_t> ScriptTimers::due() const {
  std::vector<Timer> waiting;
  std::ranges::copy_if(timers_, std::back_inserter(waiting), [this](const Timer& timer) {
    return timer.kind == TimerKind::AnimationFrame || timer.due <= now_;
  });
  std::ranges::stable_sort(waiting, [](const Timer& a, const Timer& b) {
    const bool isFrameA = a.kind == TimerKind::AnimationFrame;
    const bool isFrameB = b.kind == TimerKind::AnimationFrame;
    return isFrameA != isFrameB ? isFrameB : !isFrameA && a.due < b.due;
  });
  std::vector<std::int64_t> result;
  std::ranges::transform(waiting, std::back_inserter(result), &Timer::id);
  return result;
}

bool ScriptTimers::run(JSContext* context, DomObjects& objects, std::int64_t id) {
  const auto timer = find(id);
  // INVARIANT: A function that ran before this one can have removed it.
  if (timer == timers_.end()) {
    return true;
  }
  const JSValue callback = JS_DupValue(context, timer->callback);
  JSValue arguments = JS_DupValue(context, timer->arguments);
  const TimerKind kind = timer->kind;
  if (kind == TimerKind::Interval) {
    // INVARIANT: The times keep their distance, except after a jump over several of them.
    const ScriptTime next = timer->due + timer->interval;
    timer->due = next > now_ ? next : now_ + timer->interval;
  } else {
    if (kind == TimerKind::AnimationFrame) {
      JS_FreeValue(context, arguments);
      JSValue time = JS_NewFloat64(context, Milliseconds(now_).count());
      arguments = JS_NewArrayFrom(context, 1, &time);
    }
    remove(context, kind == TimerKind::AnimationFrame, id);
  }
  const bool succeeded =
      !JS_IsException(arguments) && RunCallback(context, objects, kind, callback, arguments);
  JS_FreeValue(context, callback);
  JS_FreeValue(context, arguments);
  return succeeded;
}

void ScriptTimers::advance(JSContext* context, DomObjects& objects, ScriptTime time) {
  now_ = time;
  for (const std::int64_t id : due()) {
    if (!objects.engine().checkLimits()) {
      return;
    }
    // INVARIANT: Each function has its own call, so that an exception ends only this function.
    objects.report(objects.engine().call(
        [this, &objects, id](JSContext* innerContext) { return run(innerContext, objects, id); }));
    // SPEC: HTML, "clean up after running script": the promise callbacks of a function run before
    // the next function.
    objects.report(objects.engine().runJobs());
  }
}

std::optional<ScriptTime> ScriptTimers::nextTime() const {
  std::optional<ScriptTime> result;
  for (const Timer& timer : timers_) {
    const ScriptTime time = timer.kind == TimerKind::AnimationFrame ? now_ : timer.due;
    result = std::min(result.value_or(time), time);
  }
  return result;
}

void AddTimerFunctions(ClassBuilder& builder) {
  JSContext* const context = builder.context();
  const JSValue global = JS_GetGlobalObject(context);
  builder.addMembers(global, kGlobalMembers);
  JS_FreeValue(context, global);
  const JSValue performance = JS_NewObject(context);
  builder.addMembers(performance, kPerformanceMembers);
  builder.addGlobal("performance", performance);
}

}  // namespace donner::script
