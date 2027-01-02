#include "donner/engine/editor/EngineEditorApp.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace donner::engine {
namespace {

class ScopedTestDir {
public:
  ScopedTestDir() {
    static std::atomic<uint64_t> counter{0};
    const char* testTmp = std::getenv("TEST_TMPDIR");
    const std::filesystem::path base = testTmp != nullptr ? std::filesystem::path(testTmp)
                                                          : std::filesystem::temp_directory_path();
    path_ = base / ("donner_engine_app_test_" + std::to_string(counter.fetch_add(1u)));
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }

  ~ScopedTestDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  const std::filesystem::path& path() const { return path_; }

private:
  std::filesystem::path path_;
};

bool HasValidPngHeader(const std::filesystem::path& path, size_t& outSize) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  outSize = bytes.size();
  return bytes.size() > 1024u && static_cast<unsigned char>(bytes[0]) == 0x89u && bytes[1] == 'P' &&
         bytes[2] == 'N' && bytes[3] == 'G';
}

TEST(EngineEditorAppTest, HeadlessDemoScriptGeneratesAllFourValidScreenshots) {
  ScopedTestDir dir;
  const std::filesystem::path projectDir = dir.path() / "demo_project";
  const std::filesystem::path shotsDir = dir.path() / "shots";

  EngineEditorApp app;
  const EditorStatus status = app.runHeadlessDemoScript(projectDir, shotsDir);
  ASSERT_TRUE(status.has_value()) << status.error();

  const std::vector<std::string> expectedFiles = {
      "01_scene_overview.png",
      "02_tile_painting.png",
      "03_svg_editor_tab.png",
      "04_play_mode.png",
  };
  for (const std::string& filename : expectedFiles) {
    size_t sizeBytes = 0;
    EXPECT_TRUE(HasValidPngHeader(shotsDir / filename, sizeBytes))
        << "Missing or invalid PNG: " << filename << " (size=" << sizeBytes << ")";
  }
}

}  // namespace
}  // namespace donner::engine
