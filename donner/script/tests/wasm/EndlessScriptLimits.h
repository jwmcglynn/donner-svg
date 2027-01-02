#pragma once
/// @file

#include <chrono>

#include "donner/script/ScriptLimits.h"

namespace donner::script {

/// Limits that end a script at the same place on every computer.
inline ScriptLimits EndlessScriptLimits() {
  ScriptLimits limits;
  limits.runTime = std::chrono::hours(1);
  limits.loadTime = std::chrono::hours(1);
  limits.timeChecks = 1'000'000;
  return limits;
}

}  // namespace donner::script
