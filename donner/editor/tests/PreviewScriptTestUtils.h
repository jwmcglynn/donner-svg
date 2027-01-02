#pragma once
/// @file

#include <chrono>

#include "donner/script/ScriptLimits.h"

namespace donner::editor {

/// Limits for the scripts of Preview that end a script at the same place on every computer, also on
/// a busy one.
inline script::ScriptLimits PreviewScriptTestLimits() {
  script::ScriptLimits limits;
  limits.runTime = std::chrono::hours(1);
  limits.loadTime = std::chrono::hours(1);
  limits.timeChecks = 10'000;
  return limits;
}

}  // namespace donner::editor
