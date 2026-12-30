#pragma once
/// @file

#include <cstdint>
#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace donner::script {

/// Result of one subtest, with the names of testharness.js.
enum class WptStatus : std::uint8_t {
  Pass,                ///< All of its assertions hold.
  Fail,                ///< An assertion does not hold, or the test threw an exception.
  Timeout,             ///< It started and did not end in time.
  NotRun,              ///< It did not start in time.
  PreconditionFailed,  ///< It needs an optional feature.
};

/// Outputs the name of the status, such as `PASS`.
std::ostream& operator<<(std::ostream& os, WptStatus status);

/// Result of a test file. A file can have failed subtests and still be \ref Ok.
enum class WptFileStatus : std::uint8_t {
  Ok,                  ///< The harness ended normally.
  Error,               ///< A script threw an exception outside of a subtest, or names occur twice.
  Timeout,             ///< The harness ended the test, because it took too long.
  PreconditionFailed,  ///< The test needs an optional feature.
  NotFinished,         ///< The harness did not end within the time of the runner.
  LimitReached,        ///< The scripts used too much time or memory, so the engine ended.
  NotLoaded,           ///< Donner cannot parse the file, or cannot start its scripts.
};

/// Outputs the name of the status, such as `OK`.
std::ostream& operator<<(std::ostream& os, WptFileStatus status);

/// A subtest that ran, or that the file announced.
struct WptSubtest {
  std::string name;                      ///< Name, which can be any text.
  WptStatus status = WptStatus::NotRun;  ///< Its result.
  std::string message;                   ///< Why it failed.
};

/// Everything that one test file reports.
struct WptResult {
  WptFileStatus status = WptFileStatus::NotLoaded;  ///< Result of the file.
  std::string message;                              ///< Reason for \ref status.
  std::vector<WptSubtest> subtests;                 ///< In the order in which the file adds them.
  std::vector<std::string> notes;                   ///< What the runner could not do.
};

/**
 * Run an SVG file that uses testharness.js.
 *
 * Donner does not run the scripts of a document by itself, so this does it as a browser would, with
 * these differences:
 *
 * - The document is complete before the first script runs.
 * - `async` and `defer` have no effect. Scripts with `type="module"` do not run.
 * - Nothing is drawn.
 *
 * The time of the document goes forward in steps of a frame, and does not depend on a clock. The
 * result is always the same.
 *
 * @param root Folder of the tests. A URL with a leading slash is relative to it.
 * @param test Path of the test below the root, with slashes.
 */
WptResult RunWptScriptTest(const std::filesystem::path& root, std::string_view test);

}  // namespace donner::script
