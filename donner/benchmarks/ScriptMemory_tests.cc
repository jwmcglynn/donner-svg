/// @file
/// C++ memory that scripts can keep. The memory limit of the engine does not include it.
///
/// This is a binary of its own, because SvgParseAllocationTracker.h replaces the global `operator
/// new`. See `//tools/ci:sanitizer_allocator_exclusions`.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>

#include "donner/benchmarks/SvgParseAllocationTracker.h"
#include "donner/script/tests/DomBindingsTestUtils.h"

namespace donner::script {
namespace {

/// The parameter is the number of listeners that a script leaves on each element.
class ScriptMemoryTest : public DomBindingsTest, public testing::WithParamInterface<int> {};

TEST_P(ScriptMemoryTest, RemovedListenersReleaseTheirMemory) {
  constexpr int kElements = 20;
  std::string contents;
  for (int i = 0; i < kElements; ++i) {
    contents += "<rect/>";
  }
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 1'000'000;
  load(contents, std::move(options));
  const std::string code =
      "for (const element of document.querySelectorAll('rect')) {"
      "  const listeners = Array.from({length: 1000}, () => () => {});"
      "  for (const f of listeners) element.addEventListener('x', f);"
      "  for (const f of listeners.slice(" +
      std::to_string(GetParam()) + ")) element.removeEventListener('x', f); }";
  // The first run makes what stays for the next one, such as the objects of the elements.
  ASSERT_THAT(run("for (const element of document.querySelectorAll('rect')) {"
                  "  const f = () => {}; element.addEventListener('x', f);"
                  "  element.removeEventListener('x', f); }"),
              testing::Eq(std::nullopt));

  benchmarks::parse_allocations::Scope scope;
  const std::optional<ScriptError> error = run(code);
  const benchmarks::parse_allocations::Snapshot memory = scope.stop();
  // A script that reaches a limit loses all its listeners, which would hide the memory.
  ASSERT_THAT(error, testing::Eq(std::nullopt));
  EXPECT_THAT(memory.liveBytes, testing::Lt(1000 * kElements));
}

INSTANTIATE_TEST_SUITE_P(ListenersThatStay, ScriptMemoryTest, testing::Values(0, 1));

}  // namespace
}  // namespace donner::script
