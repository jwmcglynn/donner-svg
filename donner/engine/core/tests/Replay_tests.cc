#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "donner/engine/core/GameLoop.h"
#include "donner/engine/core/InputMap.h"
#include "donner/engine/core/InputRecording.h"
#include "donner/engine/core/PlaySession.h"
#include "donner/engine/core/Rng.h"
#include "donner/engine/core/Scene.h"
#include "donner/engine/core/StateHash.h"
#include "donner/engine/core/System.h"
#include "donner/engine/core/World.h"

namespace donner::engine {
namespace {

struct Body {
  Vector2d velocity = Vector2d::Zero();
  int32_t ttl = 0;
  int32_t score = 0;
};

void HashBody(const Body& b, StateHasher& hasher) {
  hasher.addDouble(b.velocity.x);
  hasher.addDouble(b.velocity.y);
  hasher.addSigned(b.ttl);
  hasher.addSigned(b.score);
}

class DeterministicArenaSystem : public System {
public:
  DeterministicArenaSystem(ActionId moveRight, ActionId moveLeft, ActionId fire)
      : moveRight_(moveRight), moveLeft_(moveLeft), fire_(fire) {}

  std::string_view name() const override { return "deterministic_arena"; }

  void attach(World& world) override { world.registerHashedComponent<Body>("body", HashBody); }

  void step(World& world, const StepContext& context) override {
    const double dt = context.stepSeconds;
    const std::optional<Entity> player = world.find(StableId{1});
    if (!player.has_value()) {
      return;
    }

    auto& playerBody = world.registry().get_or_emplace<Body>(*player);
    auto& playerTransform = world.registry().get<Transform2D>(*player);

    const double move = static_cast<double>(context.input->value(moveRight_)) -
                        static_cast<double>(context.input->value(moveLeft_));
    playerBody.velocity.x = playerBody.velocity.x * 0.9 + move * 12.0 * dt;
    playerTransform.position.x += playerBody.velocity.x;
    playerTransform.rotationRadians += move * 0.05;

    if (context.input->justPressed(fire_)) {
      if (const std::optional<Entity> bolt = world.create("bolt", *player)) {
        const double jitter = context.rng->range(-0.25, 0.25);
        world.registry().emplace<Transform2D>(*bolt,
                                              Transform2D{.position = Vector2d(jitter, -1.0)});
        world.registry().emplace<Body>(
            *bolt, Body{.velocity = Vector2d(jitter, -15.0), .ttl = 30, .score = 0});
      }
    }

    // Periodically spawn a target using the seeded RNG.
    if (context.stepIndex % 25 == 0) {
      if (const std::optional<Entity> target = world.create("target")) {
        const double x = context.rng->range(-10.0, 10.0);
        const double y = context.rng->range(-5.0, 5.0);
        world.registry().emplace<Transform2D>(*target, Transform2D{.position = Vector2d(x, y)});
        world.registry().emplace<Body>(*target,
                                       Body{.velocity = Vector2d(0.0, 1.0), .ttl = 80, .score = 1});
      }
    }

    std::vector<Entity> expired;
    for (Entity e : world.entitiesById()) {
      if (e == *player) {
        continue;
      }
      auto* b = world.registry().try_get<Body>(e);
      auto* t = world.registry().try_get<Transform2D>(e);
      if (b == nullptr || t == nullptr) {
        continue;
      }
      t->position.x += b->velocity.x * dt;
      t->position.y += b->velocity.y * dt;
      --b->ttl;
      if (b->ttl <= 0) {
        playerBody.score += b->score;
        expired.push_back(e);
      }
    }

    for (Entity e : expired) {
      world.destroy(e);
    }

    if (const std::optional<Entity> prop3d = world.find(StableId{2})) {
      auto& t3 = world.registry().get<Transform3D>(*prop3d);
      t3.position.z = static_cast<double>(context.stepIndex % 120) * 0.125;
      t3.rotation = Quaterniond::FromAxisAngle({0.0, 1.0, 0.0},
                                               static_cast<double>(context.stepIndex % 360) * 0.01);
    }
  }

private:
  ActionId moveRight_;
  ActionId moveLeft_;
  ActionId fire_;
};

Scene MakeReplayScene() {
  Scene scene;
  scene.format = SceneFormat::Svg;
  scene.name = "replay_arena";

  SceneEntity player;
  player.id = StableId{1};
  player.name = "player";
  player.transform2d = Transform2D{.position = Vector2d(0.0, 0.0)};
  player.components["meta"]["team"] = json::JsonValue(int64_t{1});

  SceneEntity prop3d;
  prop3d.id = StableId{2};
  prop3d.name = "beacon";
  prop3d.transform3d = Transform3D{.position = {0.0, 2.0, 0.0}};

  scene.entities.push_back(std::move(player));
  scene.entities.push_back(std::move(prop3d));
  return scene;
}

}  // namespace

TEST(ReplayTest, SameInputsProduceIdenticalStateHashOverTenThousandSteps) {
  constexpr size_t kSteps = 10'000;
  constexpr uint64_t kSeed = 0x5eed1234ULL;

  // Build an InputMap and synthesize realistic varied keyboard/gamepad/pointer events over 10,000
  // steps, recording the resulting ActionFrames.
  InputMap inputMap;
  ASSERT_TRUE(inputMap.bind("right", InputSource::FromKey(Key::D)));
  ASSERT_TRUE(inputMap.bind("left", InputSource::FromKey(Key::A)));
  ASSERT_TRUE(inputMap.bind("fire", InputSource::FromKey(Key::Space)));
  ASSERT_TRUE(inputMap.bind("fire", InputSource::FromGamepadButton(GamepadButton::South)));
  const ActionId right = *inputMap.find("right");
  const ActionId left = *inputMap.find("left");
  const ActionId fire = *inputMap.find("fire");

  Scene sceneA = MakeReplayScene();
  PlaySessionOptions optsA;
  optsA.actionNames = inputMap.actionNames();
  PlaySession sessionA(sceneA, optsA);
  sessionA.systems().add(std::make_unique<DeterministicArenaSystem>(right, left, fire), 100);
  ASSERT_FALSE(sessionA.start(kSeed).hasError());

  Rng driverRng(999);
  std::vector<uint64_t> checkpointsA;
  checkpointsA.reserve(10);

  for (size_t step = 0; step < kSteps; ++step) {
    if (step % 17 == 0) {
      inputMap.handleEvent(driverRng.chance(0.5) ? InputEvent::KeyDown(Key::D)
                                                 : InputEvent::KeyUp(Key::D));
    }
    if (step % 23 == 0) {
      inputMap.handleEvent(driverRng.chance(0.5) ? InputEvent::KeyDown(Key::A)
                                                 : InputEvent::KeyUp(Key::A));
    }
    if (step % 11 == 0 && driverRng.chance(0.4)) {
      inputMap.handleEvent(InputEvent::KeyDown(Key::Space));
      inputMap.handleEvent(InputEvent::KeyUp(Key::Space));
    }
    if (step % 13 == 0) {
      inputMap.handleEvent(InputEvent::PointerMove(
          Vector2d(driverRng.range(-50.0, 50.0), driverRng.range(-50.0, 50.0))));
    }

    const ActionFrame frame = inputMap.sample();
    ASSERT_TRUE(sessionA.stepOnce(frame));
    if ((step + 1) % 1000 == 0) {
      checkpointsA.push_back(sessionA.stateHash());
    }
  }
  const uint64_t finalHashA = sessionA.stateHash();
  const Rng::State finalRngStateA = sessionA.rng().state();
  ASSERT_EQ(sessionA.recording().size(), kSteps);

  // Round-trip both the scene (SVG save/load) and the input recording (binary
  // serialize/deserialize).
  const ParseResult<std::string> savedScene = SaveScene(sceneA);
  ASSERT_FALSE(savedScene.hasError()) << savedScene.error();
  const ParseResult<Scene> reloadedScene = LoadScene(savedScene.result());
  ASSERT_FALSE(reloadedScene.hasError()) << reloadedScene.error();

  const std::string recordedBytes = sessionA.recording().serialize();
  const ParseResult<InputRecording> decodedRecording = InputRecording::Deserialize(recordedBytes);
  ASSERT_FALSE(decodedRecording.hasError()) << decodedRecording.error();
  ASSERT_EQ(decodedRecording.result().size(), kSteps);

  // Replay from scratch with the deserialized scene and deserialized input recording.
  Scene sceneB = reloadedScene.result();
  PlaySessionOptions optsB;
  optsB.actionNames = decodedRecording.result().actionNames();
  PlaySession sessionB(sceneB, optsB);
  sessionB.systems().add(std::make_unique<DeterministicArenaSystem>(right, left, fire), 100);
  ASSERT_FALSE(sessionB.start(kSeed).hasError());

  std::vector<uint64_t> checkpointsB;
  checkpointsB.reserve(10);
  for (size_t step = 0; step < kSteps; ++step) {
    ASSERT_TRUE(sessionB.stepOnce(decodedRecording.result().frame(step)));
    if ((step + 1) % 1000 == 0) {
      checkpointsB.push_back(sessionB.stateHash());
    }
  }

  EXPECT_EQ(checkpointsB, checkpointsA);
  EXPECT_EQ(sessionB.stateHash(), finalHashA);
  EXPECT_EQ(sessionB.rng().state(), finalRngStateA);

  // Sanity check: changing a single input frame changes the final state hash.
  Scene sceneC = reloadedScene.result();
  PlaySession sessionC(sceneC, optsB);
  sessionC.systems().add(std::make_unique<DeterministicArenaSystem>(right, left, fire), 100);
  ASSERT_FALSE(sessionC.start(kSeed).hasError());
  for (size_t step = 0; step < kSteps; ++step) {
    ActionFrame frame = decodedRecording.result().frame(step);
    if (step == 500) {
      frame.values[fire] = frame.values[fire] > 0.5f ? 0.0f : 1.0f;
    }
    ASSERT_TRUE(sessionC.stepOnce(frame));
  }
  EXPECT_NE(sessionC.stateHash(), finalHashA);
}

}  // namespace donner::engine
