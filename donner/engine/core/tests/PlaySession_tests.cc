#include "donner/engine/core/PlaySession.h"

#include <gtest/gtest.h>

#include <memory>

namespace donner::engine {
namespace {

class MoverSystem : public System {
public:
  std::string_view name() const override { return "mover"; }

  void step(World& world, const StepContext& context) override {
    for (Entity entity : world.entitiesById()) {
      if (auto* t2 = world.registry().try_get<Transform2D>(entity)) {
        t2->position.x += 60.0 * context.stepSeconds;
      }
      if (auto* comps = world.registry().try_get<SceneComponents>(entity)) {
        if (auto it = comps->components.find("stats"); it != comps->components.end()) {
          if (auto hpIt = it->second.find("hp"); hpIt != it->second.end()) {
            const int64_t hp = hpIt->second.toInt64().value_or(0);
            hpIt->second = json::JsonValue(hp - 1);
          }
        }
      }
    }
  }
};

Scene MakeTestScene() {
  Scene scene;
  scene.format = SceneFormat::Svg;
  scene.name = "test";

  SceneEntity player;
  player.id = StableId{1};
  player.name = "player";
  player.transform2d = Transform2D{.position = Vector2d(10.0, 20.0)};
  player.transform3d = Transform3D{.position = {1.0, 2.0, 3.0}};
  player.components["stats"]["hp"] = json::JsonValue(int64_t{100});
  player.components["stats"]["speed"] = json::JsonValue(5.0);
  scene.entities.push_back(std::move(player));
  return scene;
}

}  // namespace

TEST(PlaySessionTest, PlayDoesNotMutateAuthoredSceneAndStopDiscardsChanges) {
  Scene authored = MakeTestScene();
  const Scene snapshot = authored;

  PlaySession session(authored);
  session.systems().add(std::make_unique<MoverSystem>(), 100);
  ASSERT_EQ(session.state(), PlayState::Stopped);
  EXPECT_EQ(session.world(), nullptr);

  const ParseResult<bool> started = session.start(42);
  ASSERT_FALSE(started.hasError()) << started.error();
  EXPECT_EQ(session.state(), PlayState::Running);
  ASSERT_NE(session.world(), nullptr);

  const FrameTiming timing = session.advance(3.0 / 60.0, ActionFrame{});
  EXPECT_EQ(timing.steps, 3);

  const Entity livePlayer = *session.world()->find(StableId{1});
  EXPECT_NEAR(session.world()->registry().get<Transform2D>(livePlayer).position.x, 13.0, 1e-9);
  EXPECT_EQ(session.world()
                ->registry()
                .get<SceneComponents>(livePlayer)
                .components.at("stats")
                .at("hp")
                .toInt64(),
            97);

  // Authored scene is untouched during play.
  EXPECT_EQ(authored, snapshot);

  session.stop();
  EXPECT_EQ(session.state(), PlayState::Stopped);
  EXPECT_EQ(session.world(), nullptr);
  EXPECT_EQ(authored, snapshot);
}

TEST(PlaySessionTest, PauseSingleStepAndResume) {
  Scene authored = MakeTestScene();
  PlaySession session(authored);
  session.systems().add(std::make_unique<MoverSystem>(), 100);
  ASSERT_FALSE(session.start(1).hasError());

  session.pause();
  EXPECT_EQ(session.state(), PlayState::Paused);
  EXPECT_EQ(session.advance(1.0, ActionFrame{}).steps, 0);
  EXPECT_EQ(session.loop().stepCount(), 0u);

  EXPECT_TRUE(session.stepOnce());
  EXPECT_EQ(session.loop().stepCount(), 1u);
  const Entity livePlayer = *session.world()->find(StableId{1});
  EXPECT_NEAR(session.world()->registry().get<Transform2D>(livePlayer).position.x, 11.0, 1e-9);

  session.resume();
  EXPECT_EQ(session.state(), PlayState::Running);
  EXPECT_EQ(session.advance(2.0 / 60.0, ActionFrame{}).steps, 2);
  EXPECT_EQ(session.loop().stepCount(), 3u);
}

TEST(PlaySessionTest, KeepChangeCopiesSelectedValuesBackToAuthoredScene) {
  Scene authored = MakeTestScene();
  PlaySession session(authored);
  session.systems().add(std::make_unique<MoverSystem>(), 100);
  ASSERT_FALSE(session.start(7).hasError());

  // Advance 5 steps: x becomes 15, hp becomes 95.
  session.advance(5.0 / 60.0, ActionFrame{});
  session.pause();

  // Tweak live values during paused play mode.
  const Entity livePlayer = *session.world()->find(StableId{1});
  session.world()->setName(livePlayer, "hero");
  session.world()->registry().get<Transform3D>(livePlayer).position = {9.0, 8.0, 7.0};
  session.world()->registry().get<SceneComponents>(livePlayer).components["stats"]["speed"] =
      json::JsonValue(12.5);

  // Keep only speed (not hp!), transform2d, transform3d, and name.
  const ParseResult<bool> keptSpeed = session.keepComponentProperty(StableId{1}, "stats", "speed");
  ASSERT_FALSE(keptSpeed.hasError()) << keptSpeed.error();
  EXPECT_TRUE(keptSpeed.result());

  // Keeping the same value again reports false (no further change).
  const ParseResult<bool> keptAgain = session.keepComponentProperty(StableId{1}, "stats", "speed");
  ASSERT_FALSE(keptAgain.hasError());
  EXPECT_FALSE(keptAgain.result());

  const ParseResult<bool> keptT2 = session.keepTransform2D(StableId{1});
  ASSERT_FALSE(keptT2.hasError()) << keptT2.error();
  EXPECT_TRUE(keptT2.result());

  const ParseResult<bool> keptT3 = session.keepTransform3D(StableId{1});
  ASSERT_FALSE(keptT3.hasError()) << keptT3.error();
  EXPECT_TRUE(keptT3.result());

  const ParseResult<bool> keptName = session.keepName(StableId{1});
  ASSERT_FALSE(keptName.hasError()) << keptName.error();
  EXPECT_TRUE(keptName.result());

  session.stop();

  const SceneEntity* saved = authored.find(StableId{1});
  ASSERT_NE(saved, nullptr);
  EXPECT_EQ(saved->name, "hero");
  EXPECT_NEAR(saved->transform2d->position.x, 15.0, 1e-9);
  EXPECT_EQ(saved->transform3d->position, (Vector3d{9.0, 8.0, 7.0}));
  EXPECT_DOUBLE_EQ(*saved->components.at("stats").at("speed").toDouble(), 12.5);
  // hp was NOT kept, so it remains 100.
  EXPECT_EQ(saved->components.at("stats").at("hp").toInt64(), 100);
}

TEST(PlaySessionTest, KeepChangeFailsClosedForStoppedOrRuntimeOnlyEntities) {
  Scene authored = MakeTestScene();
  PlaySession session(authored);
  EXPECT_TRUE(session.keepName(StableId{1}).hasError());

  ASSERT_FALSE(session.start(0).hasError());
  const Entity runtimeOnly = *session.world()->create("bullet");
  const StableId runtimeId = session.world()->id(runtimeOnly);
  EXPECT_TRUE(session.keepName(runtimeId).hasError());
  EXPECT_TRUE(session.keepComponentProperty(StableId{1}, "missing", "x").hasError());
  EXPECT_TRUE(session.keepComponentProperty(StableId{1}, "stats", "missing").hasError());
}

}  // namespace donner::engine
