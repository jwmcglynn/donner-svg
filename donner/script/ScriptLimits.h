#pragma once
/// @file

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace donner::script {

/// What scripts can use before they are ended. See \ref ScriptEngine.
struct ScriptLimits {
  /// Memory of the engine and all of its objects. The engine can use a few times as much for a
  /// moment, until its next check ends the script. The copies that DOM functions make of their
  /// arguments have the same limit, but are counted separately.
  std::size_t memoryBytes = 16 * 1024 * 1024;

  /// Native stack, for functions that call each other. The thread that enters the engine must have
  /// more stack than this left. In WebAssembly, each active function of the engine and each call
  /// from it into Donner count for some bytes more, because browsers have another stack for calls,
  /// which cannot be measured. A larger limit there can let a script stop the whole module.
#ifdef __EMSCRIPTEN__
  std::size_t stackBytes = 128 * 1024;
#else
  std::size_t stackBytes = 256 * 1024;
#endif

  std::size_t sourceBytes = 1024 * 1024;  ///< Length of one script.

  /// Time for one outermost call into the engine. The engine checks it often, but not all the time,
  /// so a script can run somewhat longer. See also \ref pauseTime.
  std::chrono::milliseconds runTime{100};

  /// Time that does not have to count for \ref runTime, so that a pause of the computer does not
  /// stop a script. Of the time between two checks of the engine, at most 10 ms count, and the rest
  /// uses this up. A slow function looks like a pause, so all calls share it. It fills up again by
  /// 10 ms for each second. When it is used up, all real time counts.
  std::chrono::milliseconds pauseTime{1000};

  /// Real time for all `<script>` elements of a document together, when the document is parsed.
  std::chrono::milliseconds loadTime{1000};

  std::uint32_t pendingJobs = 10'000;  ///< Promise callbacks for one outermost call.

  /// Text that one outermost call writes to the document, in names and values. Counted by
  /// \ref ScriptEngine::countWritten.
  std::size_t writtenBytes = 16 * 1024 * 1024;

  /// How many more elements, texts and comments scripts can add to the document than it had when
  /// the engine was created. Removed nodes do not count, and what other code adds can count too.
  std::size_t nodes = 20'000;

  /// How many more bytes the names, attributes and texts of the document can have than when the
  /// engine was created. Each attribute counts as \ref kAttributeBytes more. Counted like
  /// \ref nodes, so unlike \ref writtenBytes, it does not count text that is gone. While a value is
  /// replaced, the old and the new one both count. Donner can need several times as much memory for
  /// parsed values, such as lists of numbers.
  std::size_t textBytes = 16 * 1024 * 1024;

  /// What an attribute counts in \ref textBytes in addition to its name and value.
  static constexpr std::size_t kAttributeBytes = 128;

  /// Event listeners of scripts that exist at the same time.
  std::size_t listeners = 4096;

  /// Timers and animation frames that wait at the same time.
  std::size_t timers = 4096;

  /// If set, ends a script after this number of checks of the time limit instead of after
  /// \ref runTime. The result then does not depend on the speed of the computer.
  std::optional<std::uint64_t> timeChecks;
};

}  // namespace donner::script
