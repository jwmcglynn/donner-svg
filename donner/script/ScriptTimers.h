#pragma once
/// @file

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

class ClassBuilder;
class DomObjects;

/// Time of a document, from its start. This is a whole number, because sums of rounded numbers
/// would drift, and an interval would then miss a time that it should reach.
using ScriptTime = std::chrono::duration<std::int64_t, std::micro>;

/// What a script asked for.
enum class TimerKind : std::uint8_t {
  Timeout,         ///< `setTimeout`: runs once.
  Interval,        ///< `setInterval`: runs again and again.
  AnimationFrame,  ///< `requestAnimationFrame`: runs once, at the next \ref ScriptTimers::advance.
};

/**
 * Functions of scripts that wait for a time.
 *
 * The clock is that of the document. It moves only in \ref advance, so there is no thread or timer.
 */
class ScriptTimers {
public:
  /// Constructor.
  ScriptTimers() = default;

  ScriptTimers(const ScriptTimers&) = delete;
  ScriptTimers& operator=(const ScriptTimers&) = delete;

  /// The current time.
  ScriptTime now() const { return now_; }

  /// Number of functions that wait.
  std::size_t size() const { return timers_.size(); }

  /**
   * Add a function.
   *
   * @param context Context of the engine.
   * @param kind When it runs.
   * @param callback A function, or a string with a script. Takes ownership.
   * @param arguments Array with the arguments for the function. Takes ownership.
   * @param delay Time to wait. Not used for \ref TimerKind::AnimationFrame.
   * @return Number for \ref remove.
   */
  std::int64_t add(TimerKind kind, JSValue callback, JSValue arguments, ScriptTime delay);

  /// Remove a function, if it still waits. As in browsers, an animation frame is not found by the
  /// number of a timer, and the other way around.
  void remove(JSContext* context, bool isAnimationFrame, std::int64_t id);

  /**
   * Set the time, and run the functions that waited for it.
   *
   * Runs timers in the order of their times, and then the animation frames. Each function runs at
   * most once, and those that are added meanwhile wait for the next call. If the time moves back,
   * only animation frames run.
   *
   * @param context Context of the engine.
   * @param objects Gets the errors of the functions.
   * @param time New time.
   */
  void advance(JSContext* context, DomObjects& objects, ScriptTime time);

  /// The time for which the next function waits. This is \ref now for an animation frame. Empty if
  /// no function waits.
  std::optional<ScriptTime> nextTime() const;

  /// Forget all functions after the engine freed all objects.
  void releaseAll() { timers_.clear(); }

private:
  struct Timer {
    std::int64_t id;
    TimerKind kind;
    JSValue callback;   ///< Owned.
    JSValue arguments;  ///< Array. Owned.
    ScriptTime due;
    ScriptTime interval;
  };

  /// Get the numbers of the functions that are due, in the order in which they run.
  std::vector<std::int64_t> due() const;

  std::vector<Timer>::iterator find(std::int64_t id);

  /// Run one function, if it still waits. Returns whether there was no exception.
  bool run(JSContext* context, DomObjects& objects, std::int64_t id);

  std::vector<Timer> timers_;  ///< In the order in which they were added.
  std::int64_t lastId_ = 0;
  ScriptTime now_{0};
};

/// Add `setTimeout`, `requestAnimationFrame`, `performance` and the functions that belong to them.
void AddTimerFunctions(ClassBuilder& builder);

}  // namespace donner::script
