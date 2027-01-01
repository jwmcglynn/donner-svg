#include "donner/script/ScriptEngine.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/stack.h>
#endif

#include <algorithm>
#include <charconv>
#include <cstring>
#include <mutex>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/AsyncifySuspendProbe.h"
#include "donner/script/QuickJsSymbols.h"
#include "donner/script/ScriptHeap.h"
#include "quickjs.h"

namespace donner::script {

namespace {

constexpr std::size_t kMaximumMessageBytes = 4096;

#ifdef __EMSCRIPTEN__
/// Free stack that an outermost call needs. The engine may use half of the free stack, and the
/// functions that scripts call need the other half. So this is the least with which scripts get all
/// of the default limit. It is half of the 512 KiB that the documentation asks for, and leaves the
/// other half to the application.
constexpr std::size_t kMinimumFreeStack = 2 * ScriptLimits{}.stackBytes;
#endif

/// Cut \p text to the maximum length of a message, between two characters.
std::string TruncateMessage(std::string_view text) {
  if (text.size() > kMaximumMessageBytes) {
    std::size_t end = kMaximumMessageBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
      --end;
    }
    text = text.substr(0, end);
  }
  return std::string(text);
}

/// Find the line number after the first "name:" in a stack trace.
std::optional<int> LineInStackTrace(std::string_view trace, std::string_view name) {
  const std::string prefix = std::string(name) + ":";
  const std::size_t position = trace.find(prefix);
  if (position == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view rest = trace.substr(position + prefix.size());
  int line = 0;
  const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), line);
  return error == std::errc() ? std::make_optional(line) : std::nullopt;
}

/// The most that counts for \ref ScriptLimits::runTime between two checks. Normally they are far
/// closer together. A longer time is a pause of the computer or a slow function, which look the
/// same.
constexpr std::chrono::milliseconds kLongestStep(10);

/// How much time has to pass until the same part of \ref ScriptLimits::pauseTime is back: 1 s for
/// 10 ms.
constexpr int kTimePerPauseTime = 100;

}  // namespace

std::ostream& operator<<(std::ostream& os, ScriptErrorType type) {
  switch (type) {
    case ScriptErrorType::Exception: return os << "Exception";
    case ScriptErrorType::SourceTooLong: return os << "SourceTooLong";
    case ScriptErrorType::MemoryLimit: return os << "MemoryLimit";
    case ScriptErrorType::TimeLimit: return os << "TimeLimit";
    case ScriptErrorType::PendingJobLimit: return os << "PendingJobLimit";
    case ScriptErrorType::WriteLimit: return os << "WriteLimit";
    case ScriptErrorType::NodeLimit: return os << "NodeLimit";
    case ScriptErrorType::ListenerLimit: return os << "ListenerLimit";
    case ScriptErrorType::TimerLimit: return os << "TimerLimit";
    case ScriptErrorType::StackTooSmall: return os << "StackTooSmall";
    case ScriptErrorType::Stopped: return os << "Stopped";
  }
  return os << "ScriptErrorType(" << static_cast<int>(type) << ")";
}

class ScriptEngine::Impl {
public:
  explicit Impl(ScriptOptions options)
      : options_(std::move(options)),
        heap_(options_.limits.memoryBytes,
              [this] {
                // INVARIANT: The heap goes past its limit, so the engine has to check it soon.
                if (runtime_ != nullptr) {
                  JS_RequestInterrupt(runtime_);
                }
              }),
        randomState_(options_.randomSeed) {}

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  bool start() {
    static constexpr JSMallocFunctions kMemoryFunctions = {
        .js_calloc = [](void* heap, std::size_t count, std::size_t size) -> void* {
          return static_cast<ScriptHeap*>(heap)->allocateZeroed(count, size);
        },
        .js_malloc = [](void* heap, std::size_t size) -> void* {
          return static_cast<ScriptHeap*>(heap)->allocate(size);
        },
        .js_free = [](void* heap,
                      void* pointer) { static_cast<ScriptHeap*>(heap)->release(pointer); },
        .js_realloc = [](void* heap, void* pointer, std::size_t size) -> void* {
          return static_cast<ScriptHeap*>(heap)->reallocate(pointer, size);
        },
        .js_malloc_usable_size = [](const void* pointer) { return ScriptHeap::SizeOf(pointer); },
    };

    // INVARIANT: No function here may be null. The engine would then ask the operating system.
    const JSRuntimeOptions options = {
        .version = JS_RUNTIME_OPTIONS_VERSION,
        .malloc_functions = &kMemoryFunctions,
        .malloc_opaque = &heap_,
        .random_bytes = &Impl::randomBytes,
        .random_opaque = this,
        .realtime_clock = &Impl::now,
        .monotonic_clock = &Impl::now,
        .timezone_offset =
            [](void* self, std::int64_t) {
              return static_cast<Impl*>(self)->options_.timezoneOffsetMinutes;
            },
        .clock_opaque = this,
    };
    runtime_ = JS_NewRuntime3(&options);
    if (runtime_ == nullptr) {
      return false;
    }
    JS_SetMaxStackSize(runtime_, options_.limits.stackBytes);
    JS_SetCanBlock(runtime_, false);
    JS_SetHostPromiseRejectionTracker(runtime_, &Impl::onRejection, this);

    context_ = JS_NewContextRaw(runtime_);
    // INVARIANT: Scripts get only the objects listed here. Proxy, typed arrays, WeakRef and atob
    // stay out: scripts rarely need them, and they are common sources of memory errors in engines.
    const bool isComplete =
        context_ != nullptr && JS_AddIntrinsicBaseObjects(context_) == 0 &&
        JS_AddIntrinsicEval(context_) == 0 && JS_AddIntrinsicDate(context_) == 0 &&
        JS_AddIntrinsicRegExp(context_) == 0 && JS_AddIntrinsicJSON(context_) == 0 &&
        JS_AddIntrinsicMapSet(context_) == 0 && JS_AddIntrinsicPromise(context_) == 0 &&
        !heap_.limitReached();
    // INVARIANT: The time limit applies to scripts only, so the check starts after the setup.
    JS_SetInterruptHandler(runtime_, &Impl::shouldStop, this);
    return isComplete;
  }

  std::optional<ScriptError> run(const ScriptSource& source) {
    const std::scoped_lock lock(mutex_);
    if (!stopped() && source.code.size() > options_.limits.sourceBytes) {
      return ScriptError{ScriptErrorType::SourceTooLong, "The script is too long", {}};
    }
    return call([this, &source](JSContext* context) {
      // INVARIANT: The engine requires a zero after the source, which a string_view does not have.
      const std::string code(source.code);
      JSEvalOptions evalOptions = {
          .version = JS_EVAL_OPTIONS_VERSION,
          .eval_flags = JS_EVAL_TYPE_GLOBAL,
          .filename = options_.sourceName.c_str(),
          .line_num = source.line,
      };
      const JSValue result = JS_Eval2(context, code.c_str(), code.size(), &evalOptions);
      const bool succeeded = !JS_IsException(result);
      JS_FreeValue(context, result);
      return succeeded;
    });
  }

  std::optional<ScriptError> call(const std::function<bool(JSContext*)>& body,
                                  const ScopeFlag& scope = {}) {
    const std::scoped_lock lock(mutex_);
    if (stopped()) {
      return ScriptError{ScriptErrorType::Stopped, "The scripts reached a limit", {}};
    }
    const bool isOutermost = activeCalls_ == 0;
    if (std::optional<ScriptError> error = isOutermost ? CheckStack() : std::nullopt) {
      limitError_ = error->type;
      releaseEngine();
      return error;
    }
    // INVARIANT: No script may suspend the thread. Most of the engine is linked without ASYNCIFY
    // (asyncify.bzl), so it could not continue.
    const ScopedNoSuspend noSuspend;
    ++activeCalls_;
    if (isOutermost) {
      startUsage(scope);
    }

    std::optional<ScriptError> error;
    if (!body(context_)) {
      error = takeException();
    }
    // INVARIANT: The limits are checked here and after each job as well, so a script that the
    // engine did not check in time never counts as a success.
    checkLimits();
    if (!isOutermost) {
      --activeCalls_;
      return innerResult(std::move(error));
    }

    finishJobs(error);
    --activeCalls_;
    keepUsage(scope);
    return limitError_ ? stop(*limitError_) : error;
  }

  std::optional<ScriptError> runJobs() {
    const std::scoped_lock lock(mutex_);
    std::optional<ScriptError> error;
    // INVARIANT: In a call inside another one, a script can still be running, and its promise
    // callbacks have to wait until it returns.
    if (activeCalls_ == 1) {
      finishJobs(error);
    }
    return innerResult(std::move(error));
  }

  const ScriptLimits& limits() const { return options_.limits; }

  bool stopped() const {
    const std::scoped_lock lock(mutex_);
    return limitError_.has_value();
  }

  std::size_t memoryUsed() const {
    const std::scoped_lock lock(mutex_);
    return heap_.used();
  }

  /// Set \ref limitError_ if the scripts used too much memory or time. Returns whether they can go
  /// on.
  bool checkLimits() {
    const std::scoped_lock lock(mutex_);
    if (limitError_) {
      return false;
    }
    ++checks_;
    const ScriptLimits& limits = options_.limits;
    if (heap_.limitReached()) {
      limitError_ = ScriptErrorType::MemoryLimit;
    } else if (limits.timeChecks ? checks_ > *limits.timeChecks : !countTime()) {
      limitError_ = ScriptErrorType::TimeLimit;
    }
    return !limitError_;
  }

  bool countWritten(std::size_t bytes) {
    const std::scoped_lock lock(mutex_);
    const std::size_t limit = options_.limits.writtenBytes;
    if (bytes > limit - writtenBytes_) {
      reachLimit(ScriptErrorType::WriteLimit);
      return false;
    }
    writtenBytes_ += bytes;
    return checkLimits();
  }

  void reachLimit(ScriptErrorType limit) {
    const std::scoped_lock lock(mutex_);
    if (!limitError_) {
      limitError_ = limit;
    }
  }

private:
  using Clock = std::chrono::steady_clock;

  /// What the calls of one scope used of the limits.
  struct Usage {
    ScopeFlag scope;
    std::uint64_t checks = 0;
    std::uint32_t jobCount = 0;
    std::size_t writtenBytes = 0;
    Clock::duration time = {};
  };

  /// Get the time that counts for the time limit.
  Clock::time_point limitNow() const {
    return options_.limitClock ? options_.limitClock() : Clock::now();
  }

  /// Get the time since the last call of this function, and fill up \ref pauseTime_ for it.
  Clock::duration takeElapsedTime() {
    const Clock::time_point now = limitNow();
    const Clock::duration elapsed = now - std::exchange(lastTime_, now);
    pauseTime_ = std::min<Clock::duration>(options_.limits.pauseTime,
                                           pauseTime_ + elapsed / kTimePerPauseTime);
    return elapsed;
  }

  /// Count the time since the last check. Returns whether the script has time left.
  bool countTime() {
    const Clock::duration elapsed = takeElapsedTime();
    const Clock::duration pause =
        std::min(std::max(elapsed - kLongestStep, Clock::duration::zero()), pauseTime_);
    pauseTime_ -= pause;
    countedTime_ += elapsed - pause;
    return countedTime_ < options_.limits.runTime;
  }

  std::vector<Usage>::iterator findUsage(const ScopeFlag& scope) {
    return std::ranges::find(usages_, scope, &Usage::scope);
  }

  /// Start to count for an outermost call, from what earlier calls with the same \p scope used.
  void startUsage(const ScopeFlag& scope) {
    std::erase_if(usages_, [](const Usage& usage) { return usage.scope->load(); });
    const auto existing = findUsage(scope);
    const Usage usage = existing != usages_.end() ? *existing : Usage();
    JS_UpdateStackTop(runtime_);
#ifdef __EMSCRIPTEN__
    // INVARIANT: Leave half of the stack to the functions that scripts call. In WebAssembly nothing
    // stops a program that writes below its stack.
    JS_SetMaxStackSize(runtime_,
                       std::min(options_.limits.stackBytes, emscripten_stack_get_free() / 2));
#endif
    checks_ = usage.checks;
    jobCount_ = usage.jobCount;
    writtenBytes_ = usage.writtenBytes;
    countedTime_ = usage.time;
    takeElapsedTime();
  }

  /// Remember what the outermost call used, for the next one with the same \p scope.
  void keepUsage(const ScopeFlag& scope) {
    if (scope == nullptr || *scope) {
      return;
    }
    Usage usage{.scope = scope,
                .checks = checks_,
                .jobCount = jobCount_,
                .writtenBytes = writtenBytes_,
                .time = countedTime_};
    const auto existing = findUsage(scope);
    if (existing != usages_.end()) {
      *existing = std::move(usage);
    } else {
      usages_.push_back(std::move(usage));
    }
  }

  struct Rejection {
    JSValue promise;
    JSValue reason;
    std::uint64_t order;
  };

  /// Fill a buffer with the SplitMix64 sequence. The values are well distributed but not secret.
  static int randomBytes(void* opaque, std::uint8_t* buffer, std::size_t length) {
    std::uint64_t& state = static_cast<Impl*>(opaque)->randomState_;
    while (length > 0) {
      state += 0x9E3779B97F4A7C15;
      std::uint64_t value = state;
      value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9;
      value = (value ^ (value >> 27)) * 0x94D049BB133111EB;
      value ^= value >> 31;
      const std::size_t count = std::min(length, sizeof(value));
      std::memcpy(buffer, &value, count);
      buffer += count;
      length -= count;
    }
    return 0;
  }

  static std::int64_t now(void* opaque) {
    const auto& clock = static_cast<Impl*>(opaque)->options_.clock;
    return clock ? clock() : 0;
  }

  /// Called by the engine from time to time while a script runs. The script cannot catch the error
  /// that follows from a result other than zero.
  static int shouldStop(JSContext*, void* opaque) {
    return static_cast<Impl*>(opaque)->checkLimits() ? 0 : 1;
  }

  static void onRejection(JSContext* context, JSValueConst promise, JSValueConst reason,
                          bool isHandled, void* opaque) {
    Impl& self = *static_cast<Impl*>(opaque);
    void* const key = JS_VALUE_GET_PTR(promise);
    const auto it = self.rejections_.find(key);
    if (!isHandled && it == self.rejections_.end()) {
      self.rejections_.emplace(
          key, Rejection{JS_DupValue(context, promise), JS_DupValue(context, reason),
                         self.rejectionCount_++});
    } else if (isHandled && it != self.rejections_.end()) {
      const Rejection rejection = it->second;
      self.rejections_.erase(it);
      JS_FreeValue(context, rejection.reason);
      JS_FreeValue(context, rejection.promise);
    }
  }

  /// Get the result of a call inside another one.
  std::optional<ScriptError> innerResult(std::optional<ScriptError> error) const {
    // INVARIANT: The outermost call reports the limit and ends the engine. Functions of the engine
    // are still active here and need its memory.
    return limitError_ ? ScriptError{ScriptErrorType::Stopped, "The scripts reached a limit", {}}
                       : std::move(error);
  }

  /// Run the promise callbacks until none waits. Sets \p error to their first error, unless there
  /// already is one.
  void finishJobs(std::optional<ScriptError>& error) {
    // INVARIANT: Describing an error can run code that reaches a limit, adds a job or rejects
    // another promise, which belongs to this call as well.
    do {
      runPendingJobs(error);
      reportRejection(error);
      checkLimits();
    } while (!limitError_ && (JS_IsJobPending(runtime_) || !rejections_.empty()));
  }

  void runPendingJobs(std::optional<ScriptError>& error) {
    for (; !limitError_ && JS_IsJobPending(runtime_); ++jobCount_) {
      if (jobCount_ == options_.limits.pendingJobs) {
        limitError_ = ScriptErrorType::PendingJobLimit;
        return;
      }
      JSContext* context = nullptr;
      if (JS_ExecutePendingJob(runtime_, &context) < 0) {
        std::optional<ScriptError> jobError = takeException();
        if (!error) {
          error = std::move(jobError);
        }
      }
      checkLimits();
    }
  }

  /// Report the first promise that was rejected and that no script handled.
  void reportRejection(std::optional<ScriptError>& error) {
    // INVARIANT: The values stay alive while the error is described. That can run code of the
    // script, which can handle the same promise and so call onRejection.
    const std::unordered_map<void*, Rejection> rejections = std::exchange(rejections_, {});
    const Rejection* first = nullptr;
    for (const auto& [key, rejection] : rejections) {
      if (first == nullptr || rejection.order < first->order) {
        first = &rejection;
      }
    }
    if (first != nullptr && !error && !limitError_) {
      error = describe(first->reason);
    }
    for (const auto& [key, rejection] : rejections) {
      JS_FreeValue(context_, rejection.reason);
      JS_FreeValue(context_, rejection.promise);
    }
  }

  std::optional<ScriptError> takeException() {
    const JSValue exception = JS_GetException(context_);
    std::optional<ScriptError> result;
    if (!limitError_) {
      result = describe(exception);
    }
    JS_FreeValue(context_, exception);
    return result;
  }

  /// Convert a value that was thrown. This can run code of the script, within the same limits.
  ScriptError describe(JSValueConst value) {
    ScriptError result{ScriptErrorType::Exception, "Unknown error", {}};
    if (const std::optional<std::string> text = toString(value)) {
      result.message = TruncateMessage(*text);
    }
    if (JS_IsError(value)) {
      const JSValue stack = JS_GetPropertyStr(context_, value, "stack");
      if (JS_IsException(stack)) {
        JS_FreeValue(context_, JS_GetException(context_));
      } else if (JS_IsString(stack)) {
        result.line = LineInStackTrace(toString(stack).value_or(""), options_.sourceName);
      }
      JS_FreeValue(context_, stack);
    }
    return result;
  }

  std::optional<std::string> toString(JSValueConst value) {
    std::size_t length = 0;
    const char* text = JS_ToCStringLen(context_, &length, value);
    if (text == nullptr) {
      JS_FreeValue(context_, JS_GetException(context_));
      return std::nullopt;
    }
    std::string result(text, length);
    JS_FreeCString(context_, text);
    return result;
  }

  /// Release the engine and everything that it owns, after \ref limitError_ was set.
  void releaseEngine() {
    // INVARIANT: Release the memory without JS_FreeRuntime. After it ran out of memory, the
    // engine's objects can be incomplete, and JS_FreeRuntime ends the process if it finds that.
    context_ = nullptr;
    runtime_ = nullptr;
    rejections_.clear();
    heap_.releaseAll();
    if (options_.onEnd) {
      options_.onEnd();
    }
  }

  /// End the engine after it reached a limit.
  ScriptError stop(ScriptErrorType type) {
    releaseEngine();
    switch (type) {
      case ScriptErrorType::MemoryLimit: return {type, "The script uses too much memory", {}};
      case ScriptErrorType::PendingJobLimit:
        return {type, "The script has too many promise callbacks", {}};
      case ScriptErrorType::WriteLimit:
        return {type, "The script writes too much text to the document", {}};
      case ScriptErrorType::NodeLimit:
        return {type, "The script adds too many elements or texts", {}};
      case ScriptErrorType::ListenerLimit:
        return {type, "The script adds too many event listeners", {}};
      case ScriptErrorType::TimerLimit: return {type, "The script adds too many timers", {}};
      default: return {type, "The script takes too long", {}};
    }
  }

  ScriptOptions options_;
  ScriptHeap heap_;
  std::uint64_t randomState_;
  JSRuntime* runtime_ = nullptr;
  JSContext* context_ = nullptr;
  mutable std::recursive_mutex mutex_;
  std::uint32_t activeCalls_ = 0;  ///< Calls that are inside each other now.
  std::vector<Usage> usages_;      ///< One for each scope that still exists.
  std::uint64_t checks_ = 0;
  std::uint32_t jobCount_ = 0;
  std::size_t writtenBytes_ = 0;
  Clock::time_point lastTime_;     ///< When the time was counted last.
  Clock::duration countedTime_{};  ///< What the current call used of ScriptLimits::runTime.
  Clock::duration pauseTime_ = options_.limits.pauseTime;  ///< What is left for all calls.
  std::optional<ScriptErrorType> limitError_;
  std::unordered_map<void*, Rejection> rejections_;
  std::uint64_t rejectionCount_ = 0;
};

ScriptEngine::ScriptEngine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

ScriptEngine::~ScriptEngine() = default;

std::optional<ScriptError> ScriptEngine::CheckStack() {
#ifdef __EMSCRIPTEN__
  const std::uintptr_t position = emscripten_stack_get_current();
  const std::uintptr_t end = emscripten_stack_get_end();
  // INVARIANT: After an overflow, the position is below the end.
  const std::size_t free = position > end ? position - end : 0;
  if (free < kMinimumFreeStack) {
    return ScriptError{ScriptErrorType::StackTooSmall,
                       "Scripts need " + std::to_string(kMinimumFreeStack / 1024) +
                           " KiB of free stack, but this thread has " +
                           std::to_string(free / 1024) +
                           " KiB. Link the module with -sSTACK_SIZE=524288 or more",
                       {}};
  }
#endif
  return std::nullopt;
}

std::unique_ptr<ScriptEngine> ScriptEngine::Create(ScriptOptions options) {
  auto impl = std::make_unique<Impl>(std::move(options));
  if (!impl->start()) {
    return nullptr;
  }
  return std::unique_ptr<ScriptEngine>(new ScriptEngine(std::move(impl)));
}

std::optional<ScriptError> ScriptEngine::run(const ScriptSource& source) {
  return impl_->run(source);
}

std::optional<ScriptError> ScriptEngine::call(const std::function<bool(JSContext*)>& body,
                                              const ScopeFlag& scope) {
  return impl_->call(body, scope);
}

std::optional<ScriptError> ScriptEngine::runJobs() {
  return impl_->runJobs();
}

bool ScriptEngine::checkLimits() {
  return impl_->checkLimits();
}

bool ScriptEngine::countWritten(std::size_t bytes) {
  return impl_->countWritten(bytes);
}

void ScriptEngine::reachLimit(ScriptErrorType limit) {
  impl_->reachLimit(limit);
}

const ScriptLimits& ScriptEngine::limits() const {
  return impl_->limits();
}

bool ScriptEngine::stopped() const {
  return impl_->stopped();
}

std::size_t ScriptEngine::memoryUsed() const {
  return impl_->memoryUsed();
}

}  // namespace donner::script
