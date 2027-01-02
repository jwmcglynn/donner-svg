#include "donner/engine/editor/EditorPanels.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "donner/editor/EditorTheme.h"
#include "donner/editor/ImGuiInternalIncludes.h"
#include "donner/engine/editor/EngineDockLayout.h"

namespace donner::engine {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

class ScopedTestDir {
public:
  ScopedTestDir() {
    static std::atomic<uint64_t> counter{0};
    const char* testTmp = std::getenv("TEST_TMPDIR");
    const std::filesystem::path base = testTmp != nullptr ? std::filesystem::path(testTmp)
                                                          : std::filesystem::temp_directory_path();
    path_ = base / ("donner_engine_panels_test_" + std::to_string(counter.fetch_add(1u)));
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

class EditorPanelsTest : public ::testing::Test {
protected:
  static constexpr float kWidth = 1440.0f;
  static constexpr float kHeight = 900.0f;

  void SetUp() override {
    IMGUI_CHECKVERSION();
    ctx_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.DisplaySize = ImVec2(kWidth, kHeight);
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.Fonts->Build();
    donner::editor::EditorTheme::Dark().applyToImGuiStyle(ImGui::GetStyle());
  }

  void TearDown() override {
    ImGui::DestroyContext(ctx_);
    ctx_ = nullptr;
  }

  ImGuiContext* ctx_ = nullptr;
};

TEST_F(EditorPanelsTest, BuildsDockLayoutAndRendersAllFivePanelsHeadlessly) {
  ScopedTestDir dir;
  EditorModel model;
  ASSERT_TRUE(model.openProject(dir.path()).has_value());
  ASSERT_TRUE(model.project()->importAssetBytes("art/hero.svg", "<svg/>").has_value());
  ASSERT_TRUE(model.project()->importAssetBytes("models/rock.gltf", "{}").has_value());

  // Register a custom game component with ranges and units.
  ASSERT_TRUE(model.components()
                  .registerComponent(ComponentDesc{
                      .typeName = "CharacterStats",
                      .displayName = "Character Stats",
                      .category = "Gameplay",
                      .fields =
                          {
                              ComponentFieldDesc{
                                  .name = "walkSpeed",
                                  .label = "Walk Speed",
                                  .kind = ComponentFieldKind::Float,
                                  .unit = "m/s",
                                  .minValue = 0.0,
                                  .maxValue = 15.0,
                                  .hasRange = true,
                                  .step = 0.25,
                                  .defaultValue = json::JsonValue(4.5),
                              },
                              ComponentFieldDesc{
                                  .name = "jumpHeight",
                                  .label = "Jump Height",
                                  .kind = ComponentFieldKind::Float,
                                  .unit = "m",
                                  .minValue = 0.5,
                                  .maxValue = 6.0,
                                  .hasRange = true,
                                  .step = 0.1,
                                  .defaultValue = json::JsonValue(2.0),
                              },
                          },
                  })
                  .has_value());

  const StableId heroId = *model.instantiateAsset("art/hero.svg", Vector3d{0, 1, 0});
  ASSERT_TRUE(model.setComponentValue(heroId, "CharacterStats", "walkSpeed", json::JsonValue(5.0))
                  .has_value());
  model.logWarning("Demo", "Check collider height");

  ToolbarPanel toolbar;
  HierarchyPanel hierarchy;
  InspectorPanel inspector;
  AssetsPanel assets;
  ConsolePanel console;

  ImGui::NewFrame();
  const float toolbarHeight =
      toolbar.render(model, EditorToolMode::Move, EditorPlayModeState::Editing, {}, kWidth);

  const ImGuiID dockId = EngineEditorDockSpaceId();
  ImGui::SetNextWindowPos(ImVec2(0.0f, toolbarHeight));
  ImGui::SetNextWindowSize(ImVec2(kWidth, kHeight - toolbarHeight));
  ImGui::Begin("##host", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoDocking);
  const EngineEditorDockNodes nodes =
      BuildEngineEditorDockLayout(dockId, EngineEditorDockParams{
                                              .size = ImVec2(kWidth, kHeight - toolbarHeight),
                                          });
  ImGui::DockSpace(dockId);
  ImGui::End();

  ImGui::Begin(kEngineSceneViewWindowName);
  ImGui::End();
  hierarchy.render(model);
  inspector.render(model);
  assets.render(model);
  console.render(model);
  RenderPlayModeFrameAccent(EditorPlayModeState::Playing, ImVec2(kWidth, kHeight));
  ImGui::Render();

  EXPECT_NE(nodes.center, 0u);
  EXPECT_NE(nodes.left, 0u);
  EXPECT_NE(nodes.right, 0u);
  EXPECT_NE(nodes.bottomLeft, 0u);
  EXPECT_NE(nodes.bottomRight, 0u);

  const ImDrawData* drawData = ImGui::GetDrawData();
  ASSERT_NE(drawData, nullptr);
  EXPECT_GT(drawData->TotalVtxCount, 0);
  EXPECT_GT(drawData->TotalIdxCount, 0);
}

TEST_F(EditorPanelsTest, InspectorClampsRegisteredComponentRangesAndRoutesThroughCommands) {
  EditorModel model;
  ComponentFieldDesc speedField{
      .name = "speed",
      .label = "Run Speed",
      .kind = ComponentFieldKind::Float,
      .unit = "m/s",
      .minValue = 1.0,
      .maxValue = 10.0,
      .hasRange = true,
      .defaultValue = json::JsonValue(4.0),
  };
  EXPECT_EQ(InspectorPanel::FormatFieldLabel(speedField), "Run Speed (m/s)");

  const StableId id = *model.createEntity("Runner");
  ASSERT_TRUE(
      InspectorPanel::ApplyFieldEdit(model, id, "Movement", speedField, json::JsonValue(99.0))
          .has_value());
  EXPECT_EQ(model.scene().find(id)->components.at("Movement").at("speed"), json::JsonValue(10.0));

  // Verify the inspector edit is undoable via EditorModel.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_EQ(model.scene().find(id)->components.count("Movement"), 0u);
}

TEST_F(EditorPanelsTest, HierarchyDropReparentAndAssetsExternalImport) {
  ScopedTestDir projectDir;
  ScopedTestDir externalDir;
  const std::filesystem::path externalSvg = externalDir.path() / "dropped_icon.svg";
  {
    std::ofstream out(externalSvg);
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\"/>";
  }

  EditorModel model;
  ASSERT_TRUE(model.openProject(projectDir.path()).has_value());

  AssetsPanel assets;
  assets.setSelectedFolder("imported");
  const auto results = assets.handleExternalFileDrop(model, {externalSvg});
  ASSERT_THAT(results, SizeIs(1));
  ASSERT_TRUE(results[0].has_value()) << results[0].error();
  EXPECT_EQ(results[0]->relativePath, "imported/dropped_icon.svg");
  EXPECT_TRUE(model.project()->findByPath("imported/dropped_icon.svg").has_value());

  const StableId parentId = *model.createEntity("Group");
  const StableId childId = *model.createEntity("Sprite");
  HierarchyPanel hierarchy;
  ASSERT_TRUE(hierarchy.handleDropReparent(model, childId, parentId).has_value());
  EXPECT_EQ(model.scene().find(childId)->parent, parentId);
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_EQ(model.scene().find(childId)->parent, std::nullopt);
}

}  // namespace
}  // namespace donner::engine
