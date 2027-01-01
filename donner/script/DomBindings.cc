#include "donner/script/DomBindings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

#include "donner/script/DomEvents.h"
#include "donner/script/DomFunctions.h"
#include "donner/script/DomObjects.h"
#include "donner/script/QuickJsSymbols.h"
#include "donner/svg/SVGElement.h"
#include "quickjs.h"

namespace donner::script {

namespace {

std::string_view AnimationEventName(svg::SVGAnimationEvent::Type type) {
  switch (type) {
    case svg::SVGAnimationEvent::Type::Begin: return "beginEvent";
    case svg::SVGAnimationEvent::Type::Repeat: return "repeatEvent";
    case svg::SVGAnimationEvent::Type::End: return "endEvent";
  }
  return {};
}

void DispatchAnimationEvents(svg::SVGDocument& document, ScriptEngine& engine, double from,
                             double to) {
  const svg::SVGAnimationEventBatch batch = document.animationEvents(from, to);
  if (!batch.complete) {
    // INVARIANT: Advancing past an incomplete batch drops it instead of retrying every frame.
    return;
  }
  for (const svg::SVGAnimationEvent& item : batch.events) {
    if (engine.stopped()) {
      break;
    }
    const std::string_view name = AnimationEventName(item.type);
    if (name.empty()) {
      continue;
    }
    svg::DomEvent event(name, {.bubbles = false,
                               .cancelable = false,
                               .timeDetail = static_cast<std::int64_t>(item.repeatIndex)});
    svg::SVGElement target = item.animation;
    std::ignore = target.dispatchEvent(event);
  }
}

}  // namespace

DomBindings::DomBindings(std::unique_ptr<DomObjects> objects)
    : objects_(std::move(objects)), lastAnimationTime_(std::nextafter(0.0, -1.0)) {}

DomBindings::~DomBindings() = default;

std::unique_ptr<DomBindings> DomBindings::Create(const svg::SVGDocument& document,
                                                 ScriptOptions options,
                                                 std::function<void(const ScriptError&)> onError) {
  std::unique_ptr<DomBindings> bindings(
      new DomBindings(std::make_unique<DomObjects>(document)));  // NOLINT: Private constructor.
  DomObjects& objects = *bindings->objects_;
  objects.setErrorHandler(std::move(onError));
  if (const std::optional<ScriptError> error = ScriptEngine::CheckStack()) {
    objects.report(error);
    return nullptr;
  }
  options.onEnd = [&objects, onEnd = std::move(options.onEnd)] {
    objects.releaseAll();
    if (onEnd) {
      onEnd();
    }
  };
  if (!options.clock) {
    options.clock = [&objects] {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(objects.timers().now()).count();
    };
  }
  bindings->engine_ = ScriptEngine::Create(std::move(options));
  if (bindings->engine_ == nullptr) {
    return nullptr;
  }
  ScriptEngine& engine = *bindings->engine_;
  const std::optional<ScriptError> error = engine.call([&](JSContext* context) {
    return objects.start(context, engine) && AddDomFunctions(context);
  });
  if (error && error->type == ScriptErrorType::StackTooSmall) {
    objects.report(error);
  }
  return error ? nullptr : std::move(bindings);
}

std::optional<ScriptError> DomBindings::setTime(std::chrono::duration<double> time) {
  if (!std::isfinite(time.count())) {
    return std::nullopt;
  }
  // INVARIANT: `Date` counts this time in nanoseconds with 64 bits.
  constexpr std::chrono::duration<double> kMaximum(9e9);
  const std::chrono::duration<double> clamped = std::clamp(time, -kMaximum, kMaximum);
  const double seconds = clamped.count();
  // INVARIANT: Check document access before advancing so skipped calls do not drop events.
  if (std::optional<svg::SVGDocument> document = objects_->document();
      document && !document->handle()->currentThreadHasAccess()) {
    double from = lastAnimationTime_.load(std::memory_order_relaxed);
    while (seconds > from &&
           !lastAnimationTime_.compare_exchange_weak(from, seconds, std::memory_order_relaxed)) {}
    if (seconds > from) {
      DispatchAnimationEvents(*document, *engine_, from, seconds);
    }
  }
  const std::optional<ScriptError> error = engine_->call([&](JSContext* context) {
    if (const std::optional<svg::SVGDocument> document = objects_->document()) {
      time_ = clamped;
      objects_->timers().advance(context, *objects_, std::chrono::round<ScriptTime>(clamped));
    }
    return true;
  });
  if (error && error->type == ScriptErrorType::Exception) {
    // INVARIANT: This comes from a rejected promise of a timer, and is no limit.
    objects_->report(error);
    return std::nullopt;
  }
  return error;
}

std::optional<std::chrono::duration<double>> DomBindings::nextTime() {
  std::optional<std::chrono::duration<double>> result;
  objects_->report(engine_->call([&](JSContext*) {
    const ScriptTimers& timers = objects_->timers();
    if (const std::optional<ScriptTime> next = timers.nextTime()) {
      // INVARIANT: The time of the timers is rounded, and must not be just after the exact time.
      // Compare whole numbers, because the conversion to seconds rounds too.
      result = *next <= timers.now() ? time_ : std::chrono::duration<double>(*next);
    }
    return true;
  }));
  return result;
}

void DomBindings::runEventAttribute(svg::DomEvent& event, std::string_view code) {
  if (code.size() > engine_->limits().sourceBytes) {
    objects_->report(ScriptError{ScriptErrorType::SourceTooLong, "The script is too long", {}});
    return;
  }
  objects_->report(engine_->call(
      [&](JSContext* context) { return RunEventAttribute(context, event, code); }, event.input()));
}

void DomBindings::collectRemovedElements() {
  std::ignore = engine_->call([this](JSContext* context) {
    if (const std::optional<svg::SVGDocument> document = objects_->document()) {
      objects_->collect(context, *document);
    }
    return true;
  });
}

std::size_t DomBindings::elementObjectCount() const {
  std::size_t count = 0;
  std::ignore = engine_->call([this, &count](JSContext*) {
    count = objects_->size();
    return true;
  });
  return count;
}

}  // namespace donner::script
