#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>

#include "donner/base/Utils.h"
#include "donner/script/ScriptEngine.h"

namespace donner::script {

/// Runs the input as a script, twice in the same engine. The limit on checks makes each input
/// behave the same on every computer. A built-in function that never checks the time runs into the
/// timeout of the fuzzer, which reports it.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string_view code(reinterpret_cast<const char*>(data), size);
  const auto engine = ScriptEngine::Create({.limits = {
                                                .memoryBytes = 4 * 1024 * 1024,
                                                .sourceBytes = 64 * 1024,
                                                .runTime = std::chrono::hours(1),
                                                .pendingJobs = 1000,
                                                .timeChecks = 2000,
                                            }});
  UTILS_RELEASE_ASSERT(engine != nullptr);
  for (int i = 0; i < 2; ++i) {
    std::ignore = engine->run({.code = code});
    UTILS_RELEASE_ASSERT(engine->memoryUsed() <= 4 * 1024 * 1024);
    UTILS_RELEASE_ASSERT(!engine->stopped() || engine->memoryUsed() == 0);
  }
  return 0;
}

}  // namespace donner::script
