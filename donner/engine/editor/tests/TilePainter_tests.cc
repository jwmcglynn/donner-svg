#include "donner/engine/editor/TilePainter.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(TilePainterTest, BrushRectangleEraseRotateHeightLevelsAndUndo) {
  EditorModel model;
  model.setTileSet(MakeDefaultTileSet());

  TilePainter painter;
  painter.selectedTileId = "ground";
  painter.heightLevel = 0;
  ASSERT_TRUE(painter.applyRectangle(model, 0, 0, 2, 0).has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(3));

  // Paint a rotated ramp on height level 1.
  painter.selectedTileId = "ramp_right";
  painter.heightLevel = 1;
  painter.rotateClockwise();
  painter.rotateClockwise();
  EXPECT_EQ(painter.rotationSteps, 2u);
  ASSERT_TRUE(painter.applyBrush(model, 2, 0).has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(4));
  EXPECT_EQ(model.scene().tileGrid.cells.at(TileCoord{2, 1, 0}).rotationSteps, 2u);

  // Erase the ramp at height level 1.
  painter.tool = TilePaintTool::Erase;
  ASSERT_TRUE(painter.applyBrush(model, 2, 0).has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(3));

  // Undo restores the ramp, then undoes the ramp paint, then undoes the rectangle.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(4));
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, SizeIs(3));
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_THAT(model.scene().tileGrid.cells, IsEmpty());
}

TEST(TilePainterTest, ComputesPlayPlaneCollisionOutlineAndSuppressesSharedEdges) {
  EditorModel model;
  model.setTileSet(MakeDefaultTileSet());

  // Place two adjacent solid tiles on z=0 (play plane) and one background tile on z=-1.
  ASSERT_TRUE(model
                  .paintTiles({
                      {TileCoord{0, 0, 0}, TileCell{"ground", 0}},
                      {TileCoord{1, 0, 0}, TileCell{"ground", 0}},
                      {TileCoord{0, 0, -1}, TileCell{"ground", 0}},
                  })
                  .has_value());

  const auto segments = ComputePlayPlaneCollisionOutline(model.scene().tileGrid, model.tileSet());
  // Two adjacent solid boxes share 1 internal vertical edge, leaving 6 perimeter segments.
  EXPECT_THAT(segments, SizeIs(6));

  // Add a ramp on top of (1, 0, 0) -> adds diagonal + right wall (bottom is shared with solid
  // below).
  ASSERT_TRUE(model.paintTiles({{TileCoord{1, 1, 0}, TileCell{"ramp_right", 0}}}).has_value());
  const auto withRamp = ComputePlayPlaneCollisionOutline(model.scene().tileGrid, model.tileSet());
  EXPECT_THAT(withRamp, SizeIs(8));
}

TEST(TilePainterTest, TileSetJsonRoundTripAndBoundsCheck) {
  const TileSetAsset def = MakeDefaultTileSet();
  const auto json = SaveTileSetJson(def);
  ASSERT_TRUE(json.has_value()) << json.error();

  const auto loaded = LoadTileSetJson(*json);
  ASSERT_TRUE(loaded.has_value()) << loaded.error();
  EXPECT_EQ(*loaded, def);

  EditorSceneLimits tight;
  tight.maxPaletteTiles = 2;
  const auto rejected = LoadTileSetJson(*json, tight);
  ASSERT_FALSE(rejected.has_value());
  EXPECT_EQ(rejected.error().code, EditorErrorCode::LimitExceeded);
}

}  // namespace
}  // namespace donner::engine
