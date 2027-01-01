/// @file

#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "donner/base/FailureSignalHandler.h"
#include "donner/svg/tool/DonnerSvgTool.h"

int main(int argc, char* argv[]) {
  donner::InstallFailureSignalHandler();

  // INVARIANT: `bazel run` starts the tool in another directory and sets BUILD_WORKING_DIRECTORY to
  // the directory of the user. Change to it, or relative paths (input files, --output) do not
  // resolve.
  if (const char* bwd = std::getenv("BUILD_WORKING_DIRECTORY")) {
    std::filesystem::current_path(bwd);
  }

  return donner::svg::RunDonnerSvgTool(argc, argv, std::cout, std::cerr);
}
