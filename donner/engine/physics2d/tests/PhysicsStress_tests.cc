#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "donner/base/Path.h"
#include "donner/engine/physics2d/PhysicsWorld2D.h"

namespace donner::engine {
namespace {

constexpr int kStressBodyCount = 500;
constexpr int kStressSteps = 120;

PhysicsWorld2D BuildStressWorld(std::vector<BodyId>& dynamicBodies) {
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, -9.81};
  cfg.fixedTimeStep = 1.0 / 60.0;
  cfg.subStepCount = 4;
  PhysicsWorld2D world(cfg);

  // Static U-shaped arena built from boxes plus a curved SVG floor bowl.
  BodyDesc wallDesc;
  wallDesc.type = BodyType::Static;
  const BodyId arena = world.createBody(wallDesc).value();
  EXPECT_TRUE(
      world.addBox(arena, BoxShape{.halfWidth = 30.0, .halfHeight = 1.0, .center = {0.0, -1.0}})
          .has_value());
  EXPECT_TRUE(
      world.addBox(arena, BoxShape{.halfWidth = 1.0, .halfHeight = 25.0, .center = {-25.0, 24.0}})
          .has_value());
  EXPECT_TRUE(
      world.addBox(arena, BoxShape{.halfWidth = 1.0, .halfHeight = 25.0, .center = {25.0, 24.0}})
          .has_value());

  const Path bowl = PathBuilder().moveTo({-22.0, 4.0}).quadTo({0.0, 0.2}, {22.0, 4.0}).build();
  ChainFromPathOptions chainOpts;
  chainOpts.twoSided = true;
  EXPECT_TRUE(world.addChainsFromPath(arena, bowl, 0.2, chainOpts).has_value());

  dynamicBodies.clear();
  dynamicBodies.reserve(kStressBodyCount);

  constexpr int kCols = 25;
  for (int i = 0; i < kStressBodyCount; ++i) {
    const int col = i % kCols;
    const int row = i / kCols;
    BodyDesc desc;
    desc.type = BodyType::Dynamic;
    desc.position = {-18.0 + static_cast<double>(col) * 1.5, 5.0 + static_cast<double>(row) * 1.15};
    desc.userTag = static_cast<uint64_t>(i + 1);
    const BodyId id = world.createBody(desc).value();

    ShapeDesc shapeDesc;
    shapeDesc.material.density = 1.0;
    shapeDesc.material.friction = 0.4;
    shapeDesc.material.restitution = 0.2;

    switch (i % 4) {
      case 0:
        EXPECT_TRUE(world.addCircle(id, CircleShape{.radius = 0.32}, shapeDesc).has_value());
        break;
      case 1:
        EXPECT_TRUE(world.addBox(id, BoxShape{.halfWidth = 0.32, .halfHeight = 0.28}, shapeDesc)
                        .has_value());
        break;
      case 2:
        EXPECT_TRUE(
            world
                .addCapsule(
                    id,
                    CapsuleShape{.center1 = {0.0, -0.15}, .center2 = {0.0, 0.15}, .radius = 0.22},
                    shapeDesc)
                .has_value());
        break;
      case 3:
        EXPECT_TRUE(
            world
                .addPolygon(id, PolygonShape{.vertices = {{-0.3, -0.2}, {0.3, -0.2}, {0.0, 0.35}}},
                            shapeDesc)
                .has_value());
        break;
    }
    dynamicBodies.push_back(id);
  }
  return world;
}

TEST(PhysicsStressTests, FiveHundredBodiesStayStableAndDeterministic) {
  std::vector<BodyId> bodiesA;
  PhysicsWorld2D worldA = BuildStressWorld(bodiesA);
  ASSERT_EQ(bodiesA.size(), static_cast<std::size_t>(kStressBodyCount));

  std::vector<BodyId> bodiesB;
  PhysicsWorld2D worldB = BuildStressWorld(bodiesB);

  for (int step = 0; step < kStressSteps; ++step) {
    worldA.step();
    worldB.step();
  }

  constexpr uint64_t kExpectedStressHash = 5441138483066173624ULL;
  EXPECT_EQ(worldA.stateHash(), kExpectedStressHash);
  EXPECT_EQ(worldA.stateHash(), worldB.stateHash());

  // Verify every single body stayed finite and inside the arena bounds.
  for (BodyId id : bodiesA) {
    const std::optional<BodyState> st = worldA.bodyState(id);
    ASSERT_TRUE(st.has_value());
    EXPECT_TRUE(std::isfinite(st->position.x));
    EXPECT_TRUE(std::isfinite(st->position.y));
    EXPECT_TRUE(std::isfinite(st->linearVelocity.x));
    EXPECT_TRUE(std::isfinite(st->linearVelocity.y));
    EXPECT_GT(st->position.x, -26.0);
    EXPECT_LT(st->position.x, 26.0);
    EXPECT_GT(st->position.y, -2.5);
  }

  // Snapshot, binary round-trip, restore, and step further to confirm stability at 500-body scale.
  const PhysicsSnapshot snap = worldA.snapshot();
  const Expected<std::vector<uint8_t>, PhysicsError> bytes = SerializeSnapshot(snap);
  ASSERT_TRUE(bytes.has_value());
  const Expected<PhysicsSnapshot, PhysicsError> decoded = DeserializeSnapshot(bytes.value());
  ASSERT_TRUE(decoded.has_value());

  PhysicsWorld2D restored;
  ASSERT_TRUE(restored.restore(decoded.value()).has_value());
  EXPECT_EQ(restored.stateHash(), worldA.stateHash());

  for (int step = 0; step < 30; ++step) {
    restored.step();
  }
  EXPECT_EQ(restored.bodyCount(), static_cast<std::size_t>(kStressBodyCount + 1));
}

}  // namespace
}  // namespace donner::engine
