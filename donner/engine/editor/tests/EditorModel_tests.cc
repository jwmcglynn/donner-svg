#include "donner/engine/editor/EditorModel.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

class ScopedTestDir {
public:
  ScopedTestDir() {
    static std::atomic<uint64_t> counter{0};
    const char* testTmp = std::getenv("TEST_TMPDIR");
    const std::filesystem::path base = testTmp != nullptr ? std::filesystem::path(testTmp)
                                                          : std::filesystem::temp_directory_path();
    path_ = base / ("donner_engine_editor_test_" + std::to_string(counter.fetch_add(1u)));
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

TEST(EditorModelTest, CreateRenameDuplicateReparentDeleteWithFullUndoRedo) {
  EditorModel model;
  EXPECT_FALSE(model.isDirty());

  const auto rootRes = model.createEntity("StageRoot");
  ASSERT_TRUE(rootRes.has_value()) << rootRes.error();
  const StableId rootId = *rootRes;
  EXPECT_TRUE(model.isDirty());
  EXPECT_THAT(model.selection(), ElementsAre(rootId));

  const auto childRes = model.createEntity("Prop", rootId);
  ASSERT_TRUE(childRes.has_value()) << childRes.error();
  const StableId childId = *childRes;

  ASSERT_TRUE(model.renameEntity(childId, "Crate").has_value());
  EXPECT_EQ(model.scene().find(childId)->name, "Crate");

  const auto dupRes = model.duplicateEntity(rootId);
  ASSERT_TRUE(dupRes.has_value()) << dupRes.error();
  const StableId dupRootId = *dupRes;
  EXPECT_THAT(model.scene().entities, SizeIs(4));
  EXPECT_EQ(model.scene().find(dupRootId)->name, "StageRoot (Copy)");

  // Reparent the duplicated root under the original root, then verify cycle rejection.
  ASSERT_TRUE(model.reparentEntity(dupRootId, rootId).has_value());
  EXPECT_EQ(model.scene().find(dupRootId)->parent, rootId);

  const EditorStatus cycleStatus = model.reparentEntity(rootId, dupRootId);
  ASSERT_FALSE(cycleStatus.has_value());
  EXPECT_EQ(cycleStatus.error().code, EditorErrorCode::CycleDetected);

  // Deleting rootId removes the entire subtree (all 4 entities).
  ASSERT_TRUE(model.deleteEntity(rootId).has_value());
  EXPECT_THAT(model.scene().entities, IsEmpty());

  // Undo delete restores all 4 entities in exact order.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_THAT(model.scene().entities, SizeIs(4));
  EXPECT_EQ(model.scene().find(dupRootId)->parent, rootId);

  // Undo all remaining commands back to clean state.
  ASSERT_TRUE(model.undo().has_value());  // reparent
  EXPECT_EQ(model.scene().find(dupRootId)->parent, std::nullopt);
  ASSERT_TRUE(model.undo().has_value());  // duplicate
  EXPECT_THAT(model.scene().entities, SizeIs(2));
  ASSERT_TRUE(model.undo().has_value());  // rename
  EXPECT_EQ(model.scene().find(childId)->name, "Prop");
  ASSERT_TRUE(model.undo().has_value());  // create child
  ASSERT_TRUE(model.undo().has_value());  // create root
  EXPECT_THAT(model.scene().entities, IsEmpty());
  EXPECT_FALSE(model.isDirty());

  // Redo everything forward again.
  for (int i = 0; i < 6; ++i) {
    ASSERT_TRUE(model.redo().has_value());
  }
  EXPECT_THAT(model.scene().entities, IsEmpty());
}

TEST(EditorModelTest, SetComponentValueAndTransformUndoRedo) {
  EditorModel model;
  const StableId id = *model.createEntity("Hero");

  Transform3D moved;
  moved.position = {3.0, 1.5, -2.0};
  ASSERT_TRUE(model.setTransform3D(id, moved).has_value());
  EXPECT_EQ(model.scene().find(id)->transform3d->position, (Vector3d{3.0, 1.5, -2.0}));

  ASSERT_TRUE(model.setComponentValue(id, "Walker", "speed", json::JsonValue(4.5)).has_value());
  EXPECT_EQ(model.scene().find(id)->components.at("Walker").at("speed"), json::JsonValue(4.5));

  ASSERT_TRUE(model.undo().has_value());
  EXPECT_EQ(model.scene().find(id)->components.count("Walker"), 0u);

  ASSERT_TRUE(model.redo().has_value());
  EXPECT_EQ(model.scene().find(id)->components.at("Walker").at("speed"), json::JsonValue(4.5));

  ASSERT_TRUE(model.removeComponent(id, "Walker").has_value());
  EXPECT_EQ(model.scene().find(id)->components.count("Walker"), 0u);
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_EQ(model.scene().find(id)->components.at("Walker").at("speed"), json::JsonValue(4.5));
}

TEST(EditorModelTest, TilePaintAndEraseUndoRedo) {
  EditorModel model;
  ASSERT_TRUE(model
                  .paintTiles({
                      {TileCoord{0, 0, 0}, TileCell{"ground", 0}},
                      {TileCoord{1, 0, 0}, TileCell{"ramp", 1}},
                  })
                  .has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(2));
  EXPECT_EQ(model.scene().tileGrid.cells.at(TileCoord{1, 0, 0}).rotationSteps, 1u);

  // Overwrite one cell and erase the other.
  ASSERT_TRUE(model.paintTiles({{TileCoord{0, 0, 0}, TileCell{"stone", 2}}}).has_value());
  EXPECT_EQ(model.scene().tileGrid.cells.at(TileCoord{0, 0, 0}).tileId, "stone");

  ASSERT_TRUE(model.eraseTiles({TileCoord{1, 0, 0}}).has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(1));

  // Undo erase restores ramp.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(2));
  EXPECT_EQ(model.scene().tileGrid.cells.at(TileCoord{1, 0, 0}).tileId, "ramp");

  // Undo overwrite restores ground.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_EQ(model.scene().tileGrid.cells.at(TileCoord{0, 0, 0}).tileId, "ground");

  // Undo initial paint clears grid.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, IsEmpty());
}

TEST(EditorModelTest, ProjectAssetsInstantiateSaveLoadAndPrefabOverrides) {
  ScopedTestDir dir;

  EditorModel model;
  ASSERT_TRUE(model.openProject(dir.path()).has_value());

  // Import an SVG, a glTF, and a Prefab asset into the project.
  ASSERT_TRUE(model.project()
                  ->importAssetBytes("art/hero.svg",
                                     "<svg xmlns=\"http://www.w3.org/2000/svg\" "
                                     "width=\"64\" height=\"64\"><circle cx=\"32\" cy=\"32\" "
                                     "r=\"24\" fill=\"#31c6b3\"/></svg>")
                  .has_value());
  ASSERT_TRUE(model.project()
                  ->importAssetBytes("models/crate.gltf", "{\"asset\":{\"version\":\"2.0\"}}")
                  .has_value());

  EditorScene prefabScene;
  prefabScene.name = "CratePrefab";
  EditorSceneEntity proto;
  proto.id = StableId{1};
  proto.name = "WoodenCrate";
  proto.transform3d = Transform3D{};
  proto.components["Stats"] = {{"hp", json::JsonValue(int64_t{10})}};
  prefabScene.entities.push_back(proto);
  const std::string prefabJson = *SaveEditorSceneJson(prefabScene);
  ASSERT_TRUE(
      model.project()->importAssetBytes("prefabs/crate.prefab.json", prefabJson).has_value());

  // Verify asset search and folder listing.
  EXPECT_THAT(model.project()->queryAssets("art", "hero", EditorAssetType::Svg), SizeIs(1));
  EXPECT_THAT(model.project()->folders(), ElementsAre("", "art", "models", "prefabs"));

  // Instantiate all three assets via commands.
  const StableId svgId = *model.instantiateAsset("art/hero.svg", Vector3d{0, 1, 0});
  const StableId gltfId = *model.instantiateAsset("models/crate.gltf", Vector3d{2, 0, 0});
  const StableId prefabId = *model.instantiateAsset("prefabs/crate.prefab.json", Vector3d{4, 0, 0});

  EXPECT_EQ(model.scene().find(svgId)->components.at("SvgSprite").at("asset"),
            json::JsonValue(std::string("art/hero.svg")));
  EXPECT_EQ(model.scene().find(gltfId)->components.at("MeshRenderer").at("meshAsset"),
            json::JsonValue(std::string("models/crate.gltf")));
  ASSERT_TRUE(model.scene().find(prefabId)->prefab.has_value());
  EXPECT_EQ(model.scene().find(prefabId)->components.at("Stats").at("hp"),
            json::JsonValue(int64_t{10}));

  // Mutating a component on a prefab instance records an override.
  ASSERT_TRUE(
      model.setComponentValue(prefabId, "Stats", "hp", json::JsonValue(int64_t{25})).has_value());
  ASSERT_THAT(model.scene().find(prefabId)->prefab->overrides, SizeIs(1));

  // Revert the override restores hp=10 and clears overrides; undo brings back hp=25.
  ASSERT_TRUE(model.revertPrefabOverride(prefabId, 0u).has_value());
  EXPECT_EQ(model.scene().find(prefabId)->components.at("Stats").at("hp"),
            json::JsonValue(int64_t{10}));
  EXPECT_THAT(model.scene().find(prefabId)->prefab->overrides, IsEmpty());

  ASSERT_TRUE(model.undo().has_value());
  EXPECT_EQ(model.scene().find(prefabId)->components.at("Stats").at("hp"),
            json::JsonValue(int64_t{25}));
  ASSERT_THAT(model.scene().find(prefabId)->prefab->overrides, SizeIs(1));

  // Apply the override writes hp=25 into the prefab asset on disk and clears overrides.
  ASSERT_TRUE(model.applyPrefabOverrides(prefabId).has_value());
  EXPECT_THAT(model.scene().find(prefabId)->prefab->overrides, IsEmpty());
  const EditorScene reloadedPrefab =
      *LoadEditorSceneJson(*model.project()->readAssetBytes("prefabs/crate.prefab.json"));
  EXPECT_EQ(reloadedPrefab.entities.front().components.at("Stats").at("hp"),
            json::JsonValue(int64_t{25}));

  // Undo apply restores original prefab file (hp=10) AND the instance's override!
  ASSERT_TRUE(model.undo().has_value());
  const EditorScene revertedPrefab =
      *LoadEditorSceneJson(*model.project()->readAssetBytes("prefabs/crate.prefab.json"));
  EXPECT_EQ(revertedPrefab.entities.front().components.at("Stats").at("hp"),
            json::JsonValue(int64_t{10}));
  ASSERT_THAT(model.scene().find(prefabId)->prefab->overrides, SizeIs(1));

  // Save scene to project and verify byte-for-byte deterministic round-trip.
  ASSERT_TRUE(model.saveScene("scenes/main.scene.json").has_value());
  EXPECT_FALSE(model.isDirty());
  const std::string savedOnce = *model.project()->readAssetBytes("scenes/main.scene.json");

  EditorModel reloaded;
  ASSERT_TRUE(reloaded.openProject(dir.path()).has_value());
  ASSERT_TRUE(reloaded.openScene("scenes/main.scene.json").has_value());
  EXPECT_EQ(reloaded.scene(), model.scene());
  EXPECT_EQ(*reloaded.serializeScene(), savedOnce);
}

TEST(EditorModelTest, RefusesPathEscapeAndUntrustedLimits) {
  ScopedTestDir dir;
  EditorModel model;
  ASSERT_TRUE(model.openProject(dir.path()).has_value());

  const auto escape = model.project()->importAssetBytes("../outside.svg", "<svg/>");
  ASSERT_FALSE(escape.has_value());
  EXPECT_EQ(escape.error().code, EditorErrorCode::PathEscape);

  const auto absPath = model.project()->resolvePath("/etc/passwd");
  ASSERT_FALSE(absPath.has_value());
  EXPECT_EQ(absPath.error().code, EditorErrorCode::PathEscape);

  EditorSceneLimits tightLimits;
  tightLimits.maxBytes = 32;
  const auto tooBig = LoadEditorSceneJson(std::string(64, ' '), tightLimits);
  ASSERT_FALSE(tooBig.has_value());
  EXPECT_EQ(tooBig.error().code, EditorErrorCode::LimitExceeded);

  const auto badJson = LoadEditorSceneJson("{\"version\":1,\"version\":1}");
  ASSERT_FALSE(badJson.has_value());
  EXPECT_EQ(badJson.error().code, EditorErrorCode::ParseError);
}

}  // namespace
}  // namespace donner::engine
