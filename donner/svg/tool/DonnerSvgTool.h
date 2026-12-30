#pragma once
/// @file

#include <iosfwd>

#include "donner/script/ScriptLimits.h"

namespace donner::svg {

/**
 * Run the donner-cli command line tool.
 *
 * @param argc Number of command line arguments.
 * @param argv Command line arguments.
 * @param out Output stream for normal user-facing output.
 * @param err Output stream for errors.
 * @param scriptLimits What the scripts of the document can use.
 * @return Process-style exit code.
 */
int RunDonnerSvgTool(int argc, char* argv[], std::ostream& out, std::ostream& err,
                     const script::ScriptLimits& scriptLimits = {});

}  // namespace donner::svg
