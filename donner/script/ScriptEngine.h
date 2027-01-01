#pragma once
/// @file

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/Utils.h"
#include "donner/script/ScriptLimits.h"

struct JSContext;

namespace donner::script {

/// Settings of a \ref ScriptEngine. By default, the same script always gives the same result.
struct ScriptOptions {
  ScriptLimits limits;  ///< What scripts can use.

  /// Returns the time for `Date`, in nanoseconds since 1970. If empty, the time is always 1970.
  std::function<std::int64_t()> clock;

  /// Returns the time that counts for \ref ScriptLimits::runTime, which must not go back. If empty,
  /// this is the real time.
  std::function<std::chrono::steady_clock::time_point()> limitClock;

  int timezoneOffsetMinutes = 0;  ///< Difference from UTC to local time, positive to the west.
  std::uint64_t randomSeed = 0;   ///< Start value for `Math.random`.

  /// Name of the document that the scripts come from, for stack traces. All scripts share it.
  std::string sourceName = "script";

  /// Called after a limit ended the engine, when all objects of the scripts are gone. It must not
  /// use the engine.
  std::function<void()> onEnd;
};

/// Text of a script and where it comes from.
struct ScriptSource {
  std::string_view code;  ///< JavaScript in UTF-8.
  int line = 1;           ///< Number of the first line of \ref code, for error messages.
};

/// Why a script ended early.
enum class ScriptErrorType : std::uint8_t {
  Exception,        ///< The script threw an exception or is not valid JavaScript.
  SourceTooLong,    ///< The script is longer than \ref ScriptLimits::sourceBytes and did not run.
  MemoryLimit,      ///< \ref ScriptLimits::memoryBytes was reached. Ends the engine.
  TimeLimit,        ///< \ref ScriptLimits::runTime was reached. Ends the engine.
  PendingJobLimit,  ///< \ref ScriptLimits::pendingJobs was reached. Ends the engine.
  WriteLimit,       ///< \ref ScriptLimits::writtenBytes or \ref ScriptLimits::textBytes was
                    ///< reached. Ends the engine.
  NodeLimit,        ///< \ref ScriptLimits::nodes was reached. Ends the engine.
  ListenerLimit,    ///< \ref ScriptLimits::listeners was reached. Ends the engine.
  TimerLimit,       ///< \ref ScriptLimits::timers was reached. Ends the engine.
  StackTooSmall,  ///< The thread has too little free stack, see \ref ScriptEngine::CheckStack. Ends
                  ///< the engine.
  Stopped,        ///< A limit was reached that another call reports.
};

/// Outputs the name of the error type.
std::ostream& operator<<(std::ostream& os, ScriptErrorType type);

/// An error of a script.
struct ScriptError {
  ScriptErrorType type = ScriptErrorType::Exception;  ///< Why the script ended early.
  std::string message;  ///< Description, at most 4 KiB. For an exception, controlled by the script.
  std::optional<int> line;  ///< Line of an exception, if it is known.
};

/**
 * Runs JavaScript that is not trusted.
 *
 * A script can compute and use the standard objects of JavaScript. It has no access to files, the
 * network or other processes, because the engine is built without the functions for them. The time
 * and random numbers come from \ref ScriptOptions, not from the system.
 *
 * Reaching a limit ends the engine. Its memory is released, and later calls to \ref run do nothing.
 * Only the stack limit is different: as in browsers, the script gets a `RangeError` that it can
 * handle.
 *
 * The limits do not protect against a memory error in the engine itself, a large C program that
 * runs in this process.
 *
 * A C++ function that a script calls can enter the engine again. The outermost call sets the limits
 * for all calls inside it, and it runs the promise callbacks. If one of the calls inside reaches a
 * limit, the engine ends when the outermost call returns.
 *
 * All functions can be called from any thread. If another thread uses the engine, they wait until
 * its outermost call returns, so do not call them with a lock that a script could need.
 */
class ScriptEngine {
public:
  /**
   * Check that the calling thread has enough free stack for an outermost call. Each outermost call
   * does this too, but creating an engine needs stack as well, so check it before.
   *
   * Only WebAssembly has this check. Emscripten gives a module 64 KiB of stack by default, and
   * nothing there stops a program that needs more.
   *
   * @return An error of the type \ref ScriptErrorType::StackTooSmall that says how to get more
   *     stack, or `std::nullopt` if there is enough.
   */
  [[nodiscard]] static std::optional<ScriptError> CheckStack();

  /**
   * Create an engine.
   *
   * @param options Settings of the engine.
   * @return The engine, or null if the memory limit is too small to start it.
   */
  static std::unique_ptr<ScriptEngine> Create(ScriptOptions options = {});

  /// Destructor. Releases all objects of the scripts without running any script code. No call may
  /// be active.
  ~ScriptEngine();

  ScriptEngine(const ScriptEngine&) = delete;
  ScriptEngine& operator=(const ScriptEngine&) = delete;

  /**
   * Run a script. An outermost call also runs the promise callbacks that it leaves behind. Global
   * variables stay for the next script.
   *
   * @param source Script to run.
   * @return The error, or `std::nullopt` if the script ran to its end.
   */
  [[nodiscard]] std::optional<ScriptError> run(const ScriptSource& source);

  /// Becomes true when a scope ends. Calls in the same scope use the same flag.
  using ScopeFlag = std::shared_ptr<const std::atomic<bool>>;

  /**
   * Enter the engine to use its C interface, for example to call a function of a script. Has the
   * same limits as \ref run.
   *
   * @param body Called with the context of the engine, unless the engine was stopped. Returns false
   *     to report the pending exception of the context. Has to release every value that it does not
   *     give to the engine.
   * @param scope Outermost calls with the same scope share the limits of one call for the time, the
   *     written bytes and the promise jobs, until the scope ends. An empty pointer is no scope.
   * @return The error, or `std::nullopt` if there was none.
   */
  [[nodiscard]] std::optional<ScriptError> call(const std::function<bool(JSContext*)>& body,
                                                const ScopeFlag& scope = {});

  /**
   * Run the promise callbacks that wait, within the limits of the current call. A call that runs
   * several functions of scripts uses this after each one, because the next function has to see the
   * effects of the callbacks. Does nothing if this call is inside another one.
   *
   * @return The first error, or `std::nullopt` if there was none.
   */
  [[nodiscard]] std::optional<ScriptError> runJobs();

  /**
   * Check the limits. A C++ function that a script called uses this after its work, because the
   * engine measures only its own.
   *
   * @return Whether the script can go on. If not, the function has to return without another
   * change. Every later check fails too, and functions of the engine rely on that.
   */
  bool checkLimits();

  /**
   * Count text that a script is about to write to the document, within the current call.
   *
   * @param bytes Length of the text.
   * @return Whether the script can go on, as for \ref checkLimits.
   */
  bool countWritten(std::size_t bytes);

  /**
   * Record that a script reached a limit, within the current call. The engine ends when the
   * outermost call returns, and that call reports the limit.
   *
   * @param limit The limit.
   */
  void reachLimit(ScriptErrorType limit);

  /// What the scripts can use.
  const ScriptLimits& limits() const UTILS_LIFETIME_BOUND;

  /// Whether a script reached a limit that ends the engine.
  bool stopped() const;

  /// Memory that the engine uses now, in bytes. Zero after it was stopped.
  std::size_t memoryUsed() const;

private:
  class Impl;

  explicit ScriptEngine(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace donner::script
