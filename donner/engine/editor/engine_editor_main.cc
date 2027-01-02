/// @file
/// Command-line entry point for the Donner Engine integrated editor example application.

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

#include "donner/engine/editor/EngineEditorApp.h"

int main(int argc, char** argv) {
  std::filesystem::path outputDir = "engine_editor_shots";
  std::filesystem::path projectDir;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if ((arg == "--headless-script" || arg == "--output") && i + 1 < argc) {
      outputDir = argv[++i];
    } else if (arg == "--project" && i + 1 < argc) {
      projectDir = argv[++i];
    } else if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: engine_editor [--headless-script <out_dir>] [--project <dir>]\n";
      return 0;
    }
  }

  if (projectDir.empty()) {
    projectDir = outputDir / "demo_project";
  }

  donner::engine::EngineEditorApp app;
  const donner::engine::EditorStatus status = app.runHeadlessDemoScript(projectDir, outputDir);
  if (!status.has_value()) {
    std::cerr << "engine_editor error: " << status.error() << "\n";
    return 1;
  }

  std::cout << "Saved headless editor screenshots to " << outputDir.string() << "\n";
  return 0;
}
