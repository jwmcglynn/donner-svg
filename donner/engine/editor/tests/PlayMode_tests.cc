#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/engine/editor/EditorPlayController.h"
#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {
namespace {

class WalkForwardSystem final : public System {
public:
  std::string_view name() const override { return "WalkForward"; }

  void step(World& world, const StepContext& context) override {
    for (Entity entity : world.entitiesById()) {
      auto* comps = world.registry().try_get<RuntimeSceneComponents>(entity);
      auto* t3 = world.registry().try_get<Transform3D>(entity);
      if (comps == nullptr || t3 == nullptr) {
        continue;
      }
      const auto it = comps->components.find("Walker");
      if (it == comps->components.end()) {
        continue;
      }
      const double speed =
          it->second.count("speed") > 0 ? it->second.at("speed").toDouble().value_or(2.0) : 2.0;
      t3->position.x += speed * context.stepSeconds;
      it->second["stepsTaken"] = json::JsonValue(static_cast<int64_t>(context.stepIndex + 1u));
    }
  }
};

class TestWalkerModule final : public GameModule {
public:
  std::string_view name() const override { return "TestWalker"; }

  void registerComponents(ComponentRegistry& registry) override {
    (void)registry.registerComponent(ComponentDesc{
        .typeName = "Walker",
        .displayName = "Walker",
        .category = "Gameplay",
        .fields =
            {
                ComponentFieldDesc{
                    .name = "speed",
                    .label = "Walk Speed",
                    .kind = ComponentFieldKind::Float,
                    .unit = "m/s",
                    .minValue = 0.0,
                    .maxValue = 20.0,
                    .hasRange = true,
                    .defaultValue = json::JsonValue(3.0),
                },
                ComponentFieldDesc{
                    .name = "stepsTaken",
                    .label = "Steps Taken",
                    .kind = ComponentFieldKind::Int,
                    .defaultValue = json::JsonValue(int64_t{0}),
                },
            },
    });
  }

  void createSystems(SystemScheduler& scheduler) override {
    scheduler.add(std::make_unique<WalkForwardSystem>(), 100);
  }

  void start(World& world, const EditorScene&) override {
    started = true;
    (void)world;
  }

  void stop(World&) override { stopped = true; }

  bool started = false;
  bool stopped = false;
};

TEST(PlayModeTest, PlayAndStopLeavesAuthoredSceneByteForByteEqual) {
  EditorModel model;
  auto module = std::make_shared<TestWalkerModule>();
  EditorPlayController play;
  play.setGameModule(module, model);

  EXPECT_NE(model.components().find("Walker"), nullptr);

  const StableId walkerId = *model.createEntity("WalkerHero");
  ASSERT_TRUE(
      model.setComponentValue(walkerId, "Walker", "speed", json::JsonValue(6.0)).has_value());
  ASSERT_TRUE(model.paintTiles({{TileCoord{0, 0, 0}, TileCell{"ground", 0}}}).has_value());

  const std::string bytesBefore = *SaveEditorSceneJson(model.scene());

  ASSERT_TRUE(play.start(model, /*seed=*/42).has_value());
  EXPECT_TRUE(module->started);
  EXPECT_EQ(play.state(), EditorPlayModeState::Playing);
  EXPECT_LT(play.lastStartDurationMs(), 500.0);

  // Advance 30 fixed steps (0.5 seconds at 60 Hz) -> live walker moves +3.0 m on X.
  const FrameTiming timing = play.advance(0.5);
  EXPECT_GT(timing.steps, 0);
  ASSERT_NE(play.liveScene(), nullptr);
  EXPECT_GT(play.liveScene()->find(walkerId)->transform3d->position.x, 0.5);

  // Pause and step once.
  play.pause();
  EXPECT_EQ(play.state(), EditorPlayModeState::Paused);
  const double xAtPause = play.liveScene()->find(walkerId)->transform3d->position.x;
  EXPECT_TRUE(play.stepOnce());
  EXPECT_GT(play.liveScene()->find(walkerId)->transform3d->position.x, xAtPause);

  // Authored scene is untouched while playing.
  EXPECT_DOUBLE_EQ(model.scene().find(walkerId)->transform3d->position.x, 0.0);

  // Stop restores everything byte-for-byte equal!
  ASSERT_TRUE(play.stop(model).has_value());
  EXPECT_TRUE(module->stopped);
  EXPECT_EQ(play.state(), EditorPlayModeState::Editing);
  const std::string bytesAfter = *SaveEditorSceneJson(model.scene());
  EXPECT_EQ(bytesAfter, bytesBefore);
}

TEST(PlayModeTest, KeepThisChangeCopiesChosenValueBackAndIsUndoable) {
  EditorModel model;
  auto module = std::make_shared<TestWalkerModule>();
  EditorPlayController play;
  play.setGameModule(module, model);

  const StableId heroId = *model.createEntity("Hero");
  const StableId npcId = *model.createEntity("Npc");
  ASSERT_TRUE(model.setComponentValue(heroId, "Walker", "speed", json::JsonValue(6.0)).has_value());
  ASSERT_TRUE(model.setComponentValue(npcId, "Walker", "speed", json::JsonValue(6.0)).has_value());

  ASSERT_TRUE(play.start(model, 7).has_value());
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(play.stepOnce());
  }

  const double liveHeroX = play.liveScene()->find(heroId)->transform3d->position.x;
  EXPECT_NEAR(liveHeroX, 1.0, 1e-6);

  // Keep ONLY hero's Transform3D and stepsTaken; discard npc's movement.
  ASSERT_TRUE(play.keepTransform3D(model, heroId).has_value());
  ASSERT_TRUE(play.keepComponentProperty(model, heroId, "Walker", "stepsTaken").has_value());
  EXPECT_EQ(play.pendingKeptChangeCount(), 2u);

  ASSERT_TRUE(play.stop(model).has_value());

  EXPECT_NEAR(model.scene().find(heroId)->transform3d->position.x, liveHeroX, 1e-6);
  EXPECT_EQ(model.scene().find(heroId)->components.at("Walker").at("stepsTaken"),
            json::JsonValue(int64_t{10}));
  EXPECT_DOUBLE_EQ(model.scene().find(npcId)->transform3d->position.x, 0.0);

  // Kept changes were committed via undoable command stack.
  ASSERT_TRUE(model.undo().has_value());
  EXPECT_DOUBLE_EQ(model.scene().find(heroId)->transform3d->position.x, 0.0);
}

}  // namespace
}  // namespace donner::engine
