#include "donner/engine/editor/EmbeddedSvgEditor.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>

#include "donner/editor/EditorTheme.h"
#include "donner/editor/ImGuiInternalIncludes.h"

namespace donner::engine {
namespace {

class ScopedTestDir {
public:
  ScopedTestDir() {
    static std::atomic<uint64_t> counter{0};
    const char* testTmp = std::getenv("TEST_TMPDIR");
    const std::filesystem::path base = testTmp != nullptr ? std::filesystem::path(testTmp)
                                                          : std::filesystem::temp_directory_path();
    path_ = base / ("donner_engine_svg_tab_test_" + std::to_string(counter.fetch_add(1u)));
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

TEST(EmbeddedSvgEditorTest, OpensTabEditsLiveUpdatesScenePreviewAndSavesToAsset) {
  ScopedTestDir dir;
  EditorModel model;
  ASSERT_TRUE(model.openProject(dir.path()).has_value());

  const std::string initialSvg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 64 64\" width=\"64\" height=\"64\">"
      "<circle id=\"orb\" cx=\"32\" cy=\"32\" r=\"20\" fill=\"#e04040\"/>"
      "</svg>";
  ASSERT_TRUE(model.project()->importAssetBytes("art/orb.svg", initialSvg).has_value());
  ASSERT_TRUE(model.instantiateAsset("art/orb.svg").has_value());

  EmbeddedSvgEditorManager svgManager;
  const auto tabRes = svgManager.openSvgAsset(model, "art/orb.svg");
  ASSERT_TRUE(tabRes.has_value()) << tabRes.error();
  EmbeddedSvgTab* tab = *tabRes;
  ASSERT_NE(tab, nullptr);
  EXPECT_EQ(svgManager.openTabCount(), 1u);
  EXPECT_FALSE(tab->isDirty());

  const uint64_t initialRev = svgManager.previewCache().revision("art/orb.svg");
  EXPECT_GT(initialRev, 0u);
  EXPECT_TRUE(svgManager.previewCache().lookup("art/orb.svg").valid());

  // Make a DOM-level attribute edit on #orb and confirm immediate scene preview cache update.
  auto orb = tab->app().document().document().querySelector("#orb");
  ASSERT_TRUE(orb.has_value());
  ASSERT_TRUE(
      tab->applyDomAttributeEdit(*orb, "fill", "#31c6b3", svgManager.previewCache()).has_value());
  EXPECT_TRUE(tab->isDirty());
  EXPECT_GT(svgManager.previewCache().revision("art/orb.svg"), initialRev);
  EXPECT_NE(tab->currentSourceText().find("#31c6b3"), std::string::npos);

  // Save back to the project asset and verify disk contents updated and dirty flag cleared.
  ASSERT_TRUE(tab->saveToProject(model, svgManager.previewCache()).has_value());
  EXPECT_FALSE(tab->isDirty());
  const std::string savedBytes = *model.project()->readAssetBytes("art/orb.svg");
  EXPECT_NE(savedBytes.find("#31c6b3"), std::string::npos);

  // Render the embedded SVG tab headlessly inside Dear ImGui to verify UI submission.
  IMGUI_CHECKVERSION();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.DisplaySize = ImVec2(1280.0f, 800.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.IniFilename = nullptr;
  io.Fonts->Build();
  donner::editor::EditorTheme::Dark().applyToImGuiStyle(ImGui::GetStyle());

  for (int frame = 0; frame < 2; ++frame) {
    ImGui::NewFrame();
    svgManager.renderTabs(model, 0);
    ImGui::Render();
  }
  EXPECT_GT(ImGui::GetDrawData()->TotalVtxCount, 0);

  ImGui::DestroyContext(ctx);
}

}  // namespace
}  // namespace donner::engine
