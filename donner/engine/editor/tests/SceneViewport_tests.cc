#include "donner/engine/editor/SceneViewport.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace donner::engine {
namespace {

using ::testing::SizeIs;

TEST(SceneViewportTest, CameraOrbitPanZoomAndProjection) {
  ViewportCamera cam;
  const Vector3d initialEye = cam.eyePosition();
  cam.orbit(0.5, 0.2);
  EXPECT_NE(cam.eyePosition(), initialEye);

  const Vector3d targetBeforePan = cam.target;
  cam.pan(40.0, -20.0, 600.0);
  EXPECT_NE(cam.target, targetBeforePan);

  const double distBeforeZoom = cam.distance;
  cam.zoom(2.0);
  EXPECT_LT(cam.distance, distBeforeZoom);

  const auto proj = cam.project(cam.target, 800, 600);
  ASSERT_TRUE(proj.has_value());
  EXPECT_NEAR(proj->x, 400.0, 1.0);
  EXPECT_NEAR(proj->y, 300.0, 1.0);
}

TEST(SceneViewportTest, RecordingViewportCapturesDrawCallsAndPicksEntities) {
  EditorModel model;
  const StableId meshId = *model.instantiateAsset("models/crate.gltf", Vector3d{0.0, 0.0, 0.0});
  const StableId svgId = *model.instantiateAsset("art/hero.svg", Vector3d{2.5, 0.0, 0.0});
  ASSERT_TRUE(model.paintTiles({{TileCoord{-2, 0, 0}, TileCell{"ground", 0}}}).has_value());

  SceneViewController controller;
  controller.camera().target = {0.0, 0.0, 0.0};
  controller.camera().yawRadians = 0.0;
  controller.camera().pitchRadians = 0.2;
  controller.camera().distance = 10.0;

  RecordingSceneViewport recorder;
  const std::vector<CollisionSegment2d> segments = {{{-2.5, 1.0}, {-1.5, 1.0}}};
  controller.renderToViewport(model, recorder, 800, 600, EditorToolMode::Move, segments);

  EXPECT_EQ(recorder.frameCount, 1u);
  EXPECT_THAT(recorder.grids, SizeIs(1));
  EXPECT_THAT(recorder.meshes, SizeIs(1));
  EXPECT_THAT(recorder.svgCards, SizeIs(1));
  EXPECT_THAT(recorder.tiles, SizeIs(1));
  EXPECT_THAT(recorder.collisionSegments, SizeIs(1));
  EXPECT_THAT(recorder.gizmos, SizeIs(1));
  EXPECT_EQ(recorder.gizmos[0].mode, GizmoMode::Move);

  // Pick directly at the projected center of meshId.
  const auto meshScreen = controller.camera().project({0.0, 0.0, 0.0}, 800, 600);
  ASSERT_TRUE(meshScreen.has_value());
  const auto hit = controller.clickPick(model, recorder, meshScreen->x, meshScreen->y);
  ASSERT_TRUE(hit.has_value());
  EXPECT_EQ(hit->entityId, meshId);
  EXPECT_EQ(model.primarySelection(), meshId);

  // Verify svgId was recorded with expected asset path.
  EXPECT_EQ(recorder.svgCards[0].id, svgId);
  EXPECT_EQ(recorder.svgCards[0].svgAssetPath, "art/hero.svg");
}

TEST(SceneViewportTest, GizmoMoveRotateScaleWithSnapAndAssetDrop) {
  EditorModel model;
  const StableId id = *model.createEntity("Block");

  SceneViewController controller;
  controller.snap().enabled = true;
  controller.snap().gridStep = 0.5;
  controller.snap().angleDegrees = 15.0;
  controller.snap().scaleStep = 0.25;

  // Move along X by 1.37 -> snapped to 1.5, committed as one undoable command.
  ASSERT_TRUE(
      controller.beginGizmoDrag(model, EditorToolMode::Move, GizmoAxis::X, {0.0, 0.0, 0.0}));
  const auto preview = controller.updateGizmoDrag({1.37, 0.9, 0.4});
  ASSERT_TRUE(preview.has_value());
  EXPECT_DOUBLE_EQ(preview->position.x, 1.5);
  EXPECT_DOUBLE_EQ(preview->position.y, 0.0);
  ASSERT_TRUE(controller.commitGizmoDrag(model).has_value());
  EXPECT_DOUBLE_EQ(model.scene().find(id)->transform3d->position.x, 1.5);

  // Undo reverts the move in a single step.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_DOUBLE_EQ(model.scene().find(id)->transform3d->position.x, 0.0);

  // Scale along all axes with snap.
  ASSERT_TRUE(
      controller.beginGizmoDrag(model, EditorToolMode::Scale, GizmoAxis::All, {0.0, 0.0, 0.0}));
  const auto scalePreview = controller.updateGizmoDrag({0.6, 0.0, 0.0});
  ASSERT_TRUE(scalePreview.has_value());
  EXPECT_DOUBLE_EQ(scalePreview->scale.x, 1.5);
  ASSERT_TRUE(controller.commitGizmoDrag(model).has_value());
  EXPECT_DOUBLE_EQ(model.scene().find(id)->transform3d->scale.y, 1.5);

  // Drop an SVG asset into the viewport center.
  const auto droppedId = controller.handleAssetDrop(model, "art/hero.svg", 400.0, 300.0, 800, 600);
  ASSERT_TRUE(droppedId.has_value()) << droppedId.error();
  EXPECT_EQ(model.scene().find(*droppedId)->components.at("SvgSprite").at("asset"),
            json::JsonValue(std::string("art/hero.svg")));
}

TEST(SceneViewportTest, SoftwareViewportProducesNonEmptyRgbaBuffer) {
  EditorModel model;
  (void)model.instantiateAsset("models/crate.gltf", Vector3d{0.0, 0.5, 0.0});
  (void)model.paintTiles({{TileCoord{0, 0, 0}, TileCell{"ground", 0}}});

  SceneViewController controller;
  SoftwareSceneViewport viewport;
  controller.renderToViewport(model, viewport, 320, 200, EditorToolMode::Move,
                              {{{-1.0, 1.0}, {1.0, 1.0}}});
  const RgbaImageView buf = viewport.colorBuffer();
  ASSERT_TRUE(buf.valid());
  EXPECT_EQ(buf.width, 320);
  EXPECT_EQ(buf.height, 200);
}

}  // namespace
}  // namespace donner::engine
