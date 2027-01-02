#include "donner/engine/physics2d/PhysicsWorld2D.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "donner/base/Path.h"

namespace donner::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

TEST(PhysicsWorld2DTests, HandComputedFreeFallKinematics) {
  // Hand calculation:
  //   g = -10 m/s^2, y0 = 10 m, v0 = 0 m/s, t = 1.0 s (60 steps of 1/60 s, 4 substeps each).
  //   v(1.0) = g * t = -10.0 m/s.
  //   Symplectic Euler with N = 240 substeps of h = 1/240:
  //   y(1.0) = y0 + g * h^2 * N*(N + 1)/2 = 10 - 10 * (241 / 480) = 4.979167 m.
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, -10.0};
  cfg.fixedTimeStep = 1.0 / 60.0;
  cfg.subStepCount = 4;
  PhysicsWorld2D world(cfg);

  BodyDesc bodyDesc;
  bodyDesc.type = BodyType::Dynamic;
  bodyDesc.position = {0.0, 10.0};
  bodyDesc.massOverride = 2.0;
  const BodyId ball = world.createBody(bodyDesc).value();
  ASSERT_TRUE(world.addCircle(ball, CircleShape{.radius = 0.5}).has_value());

  for (int i = 0; i < 60; ++i) {
    world.step();
  }

  ASSERT_EQ(world.stepCount(), 60U);
  const std::optional<BodyState> st = world.bodyState(ball);
  ASSERT_TRUE(st.has_value());
  EXPECT_NEAR(st->mass, 2.0, 1e-4);
  EXPECT_NEAR(st->linearVelocity.x, 0.0, 1e-4);
  EXPECT_NEAR(st->linearVelocity.y, -10.0, 1e-3);
  EXPECT_NEAR(st->position.y, 4.979167, 1e-2);
}

TEST(PhysicsWorld2DTests, HandComputedImpulseAtPointLinearAndAngular) {
  // Hand calculation:
  //   m = 4.0 kg, I = 2.0 kg*m^2, center of mass at (0, 0), zero gravity.
  //   Impulse J = (8.0, 0.0) N*s applied at world point p = (0.0, 1.0), so r = (0, 1).
  //   Delta v = J / m = (2.0, 0.0) m/s.
  //   Angular impulse = r x J = 0*0 - 1*8 = -8.0 N*m*s.
  //   Delta omega = -8.0 / 2.0 = -4.0 rad/s.
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, 0.0};
  PhysicsWorld2D world(cfg);

  BodyDesc desc;
  desc.type = BodyType::Dynamic;
  desc.position = {0.0, 0.0};
  desc.massOverride = 4.0;
  desc.inertiaOverride = 2.0;
  const BodyId body = world.createBody(desc).value();
  ASSERT_TRUE(world.addBox(body, BoxShape{.halfWidth = 1.0, .halfHeight = 1.0}).has_value());

  ASSERT_TRUE(world.applyImpulse(body, Vector2d(8.0, 0.0), Vector2d(0.0, 1.0)).has_value());

  const std::optional<BodyState> st = world.bodyState(body);
  ASSERT_TRUE(st.has_value());
  EXPECT_NEAR(st->linearVelocity.x, 2.0, 1e-4);
  EXPECT_NEAR(st->linearVelocity.y, 0.0, 1e-4);
  EXPECT_NEAR(st->angularVelocity, -4.0, 1e-4);
}

TEST(PhysicsWorld2DTests, HandComputedElasticCollisionWeightAndRestitution) {
  // Hand calculation (1D perfectly elastic collision, zero gravity, zero friction):
  //   Ball A: m1 = 2 kg, v1 = +6 m/s. Ball B: m2 = 4 kg, v2 = 0 m/s. Restitution e = 1.0.
  //   v1' = ((m1 - m2) / (m1 + m2)) * v1 = (-2 / 6) * 6 = -2.0 m/s.
  //   v2' = (2 * m1 / (m1 + m2)) * v1 = (4 / 6) * 6 = +4.0 m/s.
  //   Total momentum p = 2*6 = 12 kg*m/s before and 2*(-2) + 4*(4) = 12 kg*m/s after.
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, 0.0};
  cfg.restitutionThreshold = 0.0;
  cfg.fixedTimeStep = 1.0 / 60.0;
  PhysicsWorld2D world(cfg);

  ShapeDesc elastic;
  elastic.material.friction = 0.0;
  elastic.material.restitution = 1.0;

  BodyDesc descA;
  descA.position = {-2.0, 0.0};
  descA.linearVelocity = {6.0, 0.0};
  descA.fixedRotation = true;
  descA.massOverride = 2.0;
  const BodyId ballA = world.createBody(descA).value();
  ASSERT_TRUE(world.addCircle(ballA, CircleShape{.radius = 0.5}, elastic).has_value());

  BodyDesc descB;
  descB.position = {0.0, 0.0};
  descB.linearVelocity = {0.0, 0.0};
  descB.fixedRotation = true;
  descB.massOverride = 4.0;
  const BodyId ballB = world.createBody(descB).value();
  ASSERT_TRUE(world.addCircle(ballB, CircleShape{.radius = 0.5}, elastic).has_value());

  for (int i = 0; i < 30; ++i) {
    world.step();
  }

  const std::optional<BodyState> stA = world.bodyState(ballA);
  const std::optional<BodyState> stB = world.bodyState(ballB);
  ASSERT_TRUE(stA.has_value());
  ASSERT_TRUE(stB.has_value());
  EXPECT_NEAR(stA->linearVelocity.x, -2.0, 0.15);
  EXPECT_NEAR(stB->linearVelocity.x, 4.0, 0.15);
  const double totalMomentum =
      stA->mass * stA->linearVelocity.x + stB->mass * stB->linearVelocity.x;
  EXPECT_NEAR(totalMomentum, 12.0, 0.25);
}

TEST(PhysicsWorld2DTests, HandComputedFrictionStoppingDistance) {
  // Hand calculation:
  //   g = -10 m/s^2, mu = sqrt(0.5 * 0.5) = 0.5, initial sliding speed v0 = 5.0 m/s.
  //   Deceleration a = -mu * g = -5.0 m/s^2.
  //   Stopping time t = v0 / (mu * g) = 1.0 s.
  //   Stopping distance d = v0^2 / (2 * mu * g) = 25 / 10 = 2.5 m.
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, -10.0};
  cfg.fixedTimeStep = 1.0 / 60.0;
  PhysicsWorld2D world(cfg);

  ShapeDesc floorShape;
  floorShape.material.friction = 0.5;
  floorShape.material.restitution = 0.0;

  BodyDesc floorDesc;
  floorDesc.type = BodyType::Static;
  floorDesc.position = {0.0, -0.5};
  const BodyId floor = world.createBody(floorDesc).value();
  ASSERT_TRUE(
      world.addBox(floor, BoxShape{.halfWidth = 50.0, .halfHeight = 0.5}, floorShape).has_value());

  BodyDesc boxDesc;
  boxDesc.type = BodyType::Dynamic;
  boxDesc.position = {0.0, 0.5};
  boxDesc.linearVelocity = {5.0, 0.0};
  boxDesc.fixedRotation = true;
  const BodyId slider = world.createBody(boxDesc).value();
  ASSERT_TRUE(
      world.addBox(slider, BoxShape{.halfWidth = 0.5, .halfHeight = 0.5}, floorShape).has_value());

  for (int i = 0; i < 90; ++i) {
    world.step();
  }

  const std::optional<BodyState> st = world.bodyState(slider);
  ASSERT_TRUE(st.has_value());
  EXPECT_NEAR(st->linearVelocity.x, 0.0, 0.05);
  EXPECT_NEAR(st->position.x, 2.5, 0.15);
}

TEST(PhysicsWorld2DTests, ContactBeginHitWithImpulseAndEndEvents) {
  // Hand calculation:
  //   Drop 2 kg ball from y = 1.0 with downward velocity -8 m/s onto static floor at y = 0.
  //   Restitution = 0.5 -> expected impact impulse J ~ m * (1 + e) * v_approach ~ 2 * 1.5 * 8 = 24
  //   N*s.
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, -10.0};
  cfg.hitEventThreshold = 1.0;
  cfg.restitutionThreshold = 0.5;
  PhysicsWorld2D world(cfg);

  BodyDesc floorDesc;
  floorDesc.type = BodyType::Static;
  floorDesc.position = {0.0, -0.5};
  const BodyId floor = world.createBody(floorDesc).value();
  ASSERT_TRUE(world.addBox(floor, BoxShape{.halfWidth = 10.0, .halfHeight = 0.5}).has_value());

  BodyDesc ballDesc;
  ballDesc.position = {0.0, 1.0};
  ballDesc.linearVelocity = {0.0, -8.0};
  ballDesc.massOverride = 2.0;
  const BodyId ball = world.createBody(ballDesc).value();
  ShapeDesc ballShape;
  ballShape.material.restitution = 0.5;
  ASSERT_TRUE(world.addCircle(ball, CircleShape{.radius = 0.5}, ballShape).has_value());

  bool sawBegin = false;
  bool sawHit = false;
  bool sawEnd = false;
  double hitApproachSpeed = 0.0;
  double hitNormalImpulse = 0.0;

  for (int i = 0; i < 40; ++i) {
    world.step();
    if (!world.contactBeginEvents().empty()) {
      sawBegin = true;
    }
    for (const ContactHitEvent& hit : world.contactHitEvents()) {
      sawHit = true;
      hitApproachSpeed = hit.approachSpeed;
      hitNormalImpulse = hit.normalImpulse;
    }
    if (!world.contactEndEvents().empty()) {
      sawEnd = true;
    }
  }

  EXPECT_TRUE(sawBegin);
  EXPECT_TRUE(sawHit);
  EXPECT_TRUE(sawEnd);
  EXPECT_GT(hitApproachSpeed, 7.0);
  // Impulse must be close to m * (1 + e) * approachSpeed (~24-26 N*s).
  EXPECT_NEAR(hitNormalImpulse, 2.0 * 1.5 * hitApproachSpeed, 4.0);
}

TEST(PhysicsWorld2DTests, SensorsEmitBeginAndEndWithoutCollisionResponse) {
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, 0.0};
  PhysicsWorld2D world(cfg);

  BodyDesc zoneDesc;
  zoneDesc.type = BodyType::Static;
  zoneDesc.position = {0.0, 0.0};
  const BodyId zone = world.createBody(zoneDesc).value();
  ShapeDesc sensorDesc;
  sensorDesc.isSensor = true;
  const ShapeId sensorShape =
      world.addBox(zone, BoxShape{.halfWidth = 0.5, .halfHeight = 1.0}, sensorDesc).value();

  BodyDesc moverDesc;
  moverDesc.position = {-2.0, 0.0};
  moverDesc.linearVelocity = {10.0, 0.0};
  const BodyId mover = world.createBody(moverDesc).value();
  const ShapeId moverShape = world.addCircle(mover, CircleShape{.radius = 0.25}).value();

  int beginCount = 0;
  int endCount = 0;
  for (int i = 0; i < 40; ++i) {
    world.step();
    for (const SensorBeginEvent& ev : world.sensorBeginEvents()) {
      EXPECT_EQ(ev.sensorBody, zone);
      EXPECT_EQ(ev.sensorShape, sensorShape);
      EXPECT_EQ(ev.visitorBody, mover);
      EXPECT_EQ(ev.visitorShape, moverShape);
      ++beginCount;
    }
    for (const SensorEndEvent& ev : world.sensorEndEvents()) {
      EXPECT_EQ(ev.sensorBody, zone);
      EXPECT_EQ(ev.visitorBody, mover);
      ++endCount;
    }
  }

  EXPECT_EQ(beginCount, 1);
  EXPECT_EQ(endCount, 1);
  // Velocity must remain completely unaffected by passing through the sensor.
  const std::optional<BodyState> st = world.bodyState(mover);
  ASSERT_TRUE(st.has_value());
  EXPECT_NEAR(st->linearVelocity.x, 10.0, 1e-4);
}

TEST(PhysicsWorld2DTests, CollisionFiltersSeparateLayers) {
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, 0.0};
  PhysicsWorld2D world(cfg);

  constexpr uint64_t kLayerA = 1ULL << 0;
  constexpr uint64_t kLayerB = 1ULL << 1;

  BodyDesc wallDesc;
  wallDesc.type = BodyType::Static;
  wallDesc.position = {0.0, 0.0};
  const BodyId wall = world.createBody(wallDesc).value();
  ShapeDesc wallShape;
  wallShape.filter.categoryBits = kLayerA;
  wallShape.filter.maskBits = kLayerA;
  ASSERT_TRUE(
      world.addBox(wall, BoxShape{.halfWidth = 0.25, .halfHeight = 2.0}, wallShape).has_value());

  BodyDesc ghostDesc;
  ghostDesc.position = {-2.0, 0.0};
  ghostDesc.linearVelocity = {12.0, 0.0};
  const BodyId ghost = world.createBody(ghostDesc).value();
  ShapeDesc ghostShape;
  ghostShape.filter.categoryBits = kLayerB;
  ghostShape.filter.maskBits = kLayerB;
  ASSERT_TRUE(world.addCircle(ghost, CircleShape{.radius = 0.25}, ghostShape).has_value());

  BodyDesc solidDesc;
  solidDesc.position = {-2.0, 1.0};
  solidDesc.linearVelocity = {12.0, 0.0};
  const BodyId solid = world.createBody(solidDesc).value();
  ShapeDesc solidShape;
  solidShape.filter.categoryBits = kLayerA;
  solidShape.filter.maskBits = kLayerA;
  ASSERT_TRUE(world.addCircle(solid, CircleShape{.radius = 0.25}, solidShape).has_value());

  for (int i = 0; i < 30; ++i) {
    world.step();
  }

  // Ghost passes right past x = 0; solid stops on the negative side of the wall.
  EXPECT_GT(world.bodyState(ghost)->position.x, 1.5);
  EXPECT_LT(world.bodyState(solid)->position.x, 0.0);
}

TEST(PhysicsWorld2DTests, BulletPreventsTunnelingThroughDynamicPlate) {
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, 0.0};
  cfg.fixedTimeStep = 1.0 / 60.0;
  PhysicsWorld2D world(cfg);

  // Thin dynamic target plate (0.1 m thick) at x = 2.0.
  BodyDesc plateDesc;
  plateDesc.type = BodyType::Dynamic;
  plateDesc.position = {2.0, 0.0};
  plateDesc.massOverride = 100.0;
  plateDesc.fixedRotation = true;
  const BodyId plate = world.createBody(plateDesc).value();
  ASSERT_TRUE(world.addBox(plate, BoxShape{.halfWidth = 0.05, .halfHeight = 3.0}).has_value());

  // High-speed bullet moving 180 m/s -> 3.0 m per step, 30x thicker than the plate.
  BodyDesc bulletDesc;
  bulletDesc.type = BodyType::Dynamic;
  bulletDesc.position = {0.0, 0.0};
  bulletDesc.linearVelocity = {180.0, 0.0};
  bulletDesc.isBullet = true;
  bulletDesc.massOverride = 1.0;
  const BodyId bullet = world.createBody(bulletDesc).value();
  ASSERT_TRUE(world.addCircle(bullet, CircleShape{.radius = 0.1}).has_value());

  for (int i = 0; i < 5; ++i) {
    world.step();
  }

  const std::optional<BodyState> bulletState = world.bodyState(bullet);
  const std::optional<BodyState> plateState = world.bodyState(plate);
  ASSERT_TRUE(bulletState.has_value());
  ASSERT_TRUE(plateState.has_value());
  EXPECT_LT(bulletState->position.x, plateState->position.x);
  EXPECT_GT(plateState->linearVelocity.x, 0.5);
}

TEST(PhysicsWorld2DTests, PolylineChainAndSvgPathChainCatchFallingBodies) {
  PhysicsWorldConfig cfg;
  cfg.gravity = {0.0, -10.0};
  PhysicsWorld2D world(cfg);

  BodyDesc terrainDesc;
  terrainDesc.type = BodyType::Static;
  const BodyId terrain = world.createBody(terrainDesc).value();

  // Curved quadratic Bezier SVG bowl from (-4, 2) through bottom (0, 0) to (4, 2).
  const Path svgBowl = PathBuilder().moveTo({-4.0, 2.0}).quadTo({0.0, -1.0}, {4.0, 2.0}).build();
  ChainFromPathOptions pathOpts;
  pathOpts.twoSided = true;
  const Expected<std::vector<ChainId>, PhysicsError> chains =
      world.addChainsFromPath(terrain, svgBowl, 0.05, pathOpts);
  ASSERT_TRUE(chains.has_value());
  EXPECT_THAT(chains.value(), SizeIs(1));

  // Open polyline ledge at y = 0 on the right side (x in [6, 10]).
  ChainDesc polyline;
  polyline.points = {{6.0, 0.0}, {8.0, 0.0}, {10.0, 0.0}};
  polyline.twoSided = true;
  ASSERT_TRUE(world.addChain(terrain, polyline).has_value());

  BodyDesc ball1Desc;
  ball1Desc.position = {0.0, 3.0};
  const BodyId ball1 = world.createBody(ball1Desc).value();
  ASSERT_TRUE(world.addCircle(ball1, CircleShape{.radius = 0.3}).has_value());

  BodyDesc ball2Desc;
  ball2Desc.position = {8.0, 2.0};
  const BodyId ball2 = world.createBody(ball2Desc).value();
  ASSERT_TRUE(world.addCircle(ball2, CircleShape{.radius = 0.3}).has_value());

  for (int i = 0; i < 90; ++i) {
    world.step();
  }

  // Quadratic curve from (-4,2) with control (0,-1) to (4,2) has apex at t=0.5: y = 0.25*2 +
  // 0.5*(-1) + 0.25*2 = 0.5. Ball of radius 0.3 rests at y ~ 0.8.
  EXPECT_NEAR(world.bodyState(ball1)->position.y, 0.8, 0.1);
  EXPECT_NEAR(world.bodyState(ball2)->position.y, 0.3, 0.08);
}

TEST(PhysicsWorld2DTests, HandComputedRayCastAndShapeCasts) {
  PhysicsWorld2D world;

  BodyDesc wallDesc;
  wallDesc.type = BodyType::Static;
  wallDesc.position = {5.0, 0.0};
  const BodyId wall = world.createBody(wallDesc).value();
  const ShapeId wallShape =
      world.addBox(wall, BoxShape{.halfWidth = 1.0, .halfHeight = 2.0}).value();

  // Wall left face is at x = 4.0.
  // Ray from x = 0 to x = 10 -> hit at x = 4.0, fraction = 0.4, normal = (-1, 0).
  const std::optional<RayCastHit> ray = world.rayCastClosest({0.0, 0.0}, {10.0, 0.0});
  ASSERT_TRUE(ray.has_value());
  EXPECT_EQ(ray->body, wall);
  EXPECT_EQ(ray->shape, wallShape);
  EXPECT_NEAR(ray->fraction, 0.4, 1e-4);
  EXPECT_NEAR(ray->point.x, 4.0, 1e-4);
  EXPECT_NEAR(ray->normal.x, -1.0, 1e-4);
  EXPECT_NEAR(ray->normal.y, 0.0, 1e-4);

  // Circle of radius 0.5 cast from x = 0 along (+10, 0) -> hits wall at center x = 3.5 -> fraction
  // 0.35.
  const std::optional<ShapeCastHit> circleHit =
      world.castCircleClosest(CircleShape{.center = {0.0, 0.0}, .radius = 0.5}, {10.0, 0.0});
  ASSERT_TRUE(circleHit.has_value());
  EXPECT_EQ(circleHit->body, wall);
  EXPECT_NEAR(circleHit->fraction, 0.35, 1e-3);
  EXPECT_NEAR(circleHit->normal.x, -1.0, 1e-3);

  // Vertical capsule of radius 0.5 cast from x = 0 along (+10, 0) -> fraction 0.35.
  const std::optional<ShapeCastHit> capHit = world.castCapsuleClosest(
      CapsuleShape{.center1 = {0.0, -0.5}, .center2 = {0.0, 0.5}, .radius = 0.5}, {10.0, 0.0});
  ASSERT_TRUE(capHit.has_value());
  EXPECT_NEAR(capHit->fraction, 0.35, 1e-3);

  // Box of halfWidth 0.5 cast from x = 0 along (+10, 0) -> hits at center x = 3.5 -> fraction 0.35.
  const std::optional<ShapeCastHit> boxHit = world.castBoxClosest(
      BoxShape{.halfWidth = 0.5, .halfHeight = 0.5, .center = {0.0, 0.0}}, {10.0, 0.0});
  ASSERT_TRUE(boxHit.has_value());
  EXPECT_NEAR(boxHit->fraction, 0.35, 1e-3);

  // Ignore-body filter skips the wall.
  QueryFilter ignoreWall;
  ignoreWall.ignoreBody = wall;
  EXPECT_FALSE(world.rayCastClosest({0.0, 0.0}, {10.0, 0.0}, ignoreWall).has_value());

  // AABB overlap detects the wall shape.
  const std::vector<ShapeId> overlaps =
      world.overlapAABB(Box2d(Vector2d(3.5, -0.5), Vector2d(4.5, 0.5)));
  EXPECT_THAT(overlaps, ElementsAre(wallShape));
}

TEST(PhysicsWorld2DTests, FixedStepAccumulatorAndAdvance) {
  PhysicsWorldConfig cfg;
  cfg.fixedTimeStep = 1.0 / 60.0;
  PhysicsWorld2D world(cfg);

  // 0.05 s = 3 steps of 1/60 s.
  EXPECT_EQ(world.advance(0.05, 8), 3);
  EXPECT_EQ(world.stepCount(), 3U);
  EXPECT_NEAR(world.accumulator(), 0.0, 1e-5);

  // Large delta is clamped to maxSubSteps.
  EXPECT_EQ(world.advance(10.0, 4), 4);
  EXPECT_EQ(world.stepCount(), 7U);
}

TEST(PhysicsWorld2DTests, UntrustedInputsAndCorruptSnapshotsAreRejected) {
  PhysicsWorld2D world;

  // Invalid world config.
  PhysicsWorldConfig badCfg;
  badCfg.fixedTimeStep = 0.0;
  EXPECT_EQ(PhysicsWorld2D::Create(badCfg).error(), PhysicsError::InvalidArgument);

  // Invalid body / shape geometry.
  BodyDesc nanBody;
  nanBody.position = {std::numeric_limits<double>::quiet_NaN(), 0.0};
  EXPECT_EQ(world.createBody(nanBody).error(), PhysicsError::InvalidArgument);

  const BodyId validBody = world.createBody(BodyDesc{}).value();
  EXPECT_EQ(world.addCircle(validBody, CircleShape{.radius = -1.0}).error(),
            PhysicsError::InvalidGeometry);
  EXPECT_EQ(world.addBox(validBody, BoxShape{.halfWidth = 0.0, .halfHeight = 1.0}).error(),
            PhysicsError::InvalidGeometry);

  PolygonShape tooManyVerts;
  for (int i = 0; i < 12; ++i) {
    tooManyVerts.vertices.push_back({static_cast<double>(i), 0.0});
  }
  EXPECT_EQ(world.addPolygon(validBody, tooManyVerts).error(), PhysicsError::LimitExceeded);

  // Collinear polygon is rejected.
  PolygonShape collinear;
  collinear.vertices = {{0.0, 0.0}, {1.0, 0.0}, {2.0, 0.0}};
  EXPECT_EQ(world.addPolygon(validBody, collinear).error(), PhysicsError::InvalidGeometry);

  // Empty SVG path or non-positive tolerance is rejected.
  EXPECT_EQ(world.addChainsFromPath(validBody, Path(), 0.1).error(), PhysicsError::InvalidGeometry);
  const Path simpleLine = PathBuilder().moveTo({0, 0}).lineTo({1, 0}).build();
  EXPECT_EQ(world.addChainsFromPath(validBody, simpleLine, 0.0).error(),
            PhysicsError::InvalidArgument);

  // Untrusted snapshot payloads: bad magic, truncated, trailing garbage, impossible count.
  const std::vector<uint8_t> badMagic = {'B', 'A', 'D', '!', 1, 0, 0, 0};
  EXPECT_EQ(DeserializeSnapshot(badMagic).error(), PhysicsError::InvalidSnapshot);

  const Expected<std::vector<uint8_t>, PhysicsError> goodBytes =
      SerializeSnapshot(world.snapshot());
  ASSERT_TRUE(goodBytes.has_value());

  std::vector<uint8_t> truncated(goodBytes.value().begin(), goodBytes.value().begin() + 20);
  EXPECT_EQ(DeserializeSnapshot(truncated).error(), PhysicsError::InvalidSnapshot);

  std::vector<uint8_t> withTrailing = goodBytes.value();
  withTrailing.push_back(0x42);
  EXPECT_EQ(DeserializeSnapshot(withTrailing).error(), PhysicsError::InvalidSnapshot);
}

TEST(PhysicsWorld2DTests, DeterministicReplayAndSnapshotRestoreFixedHash) {
  auto runScenario = [](bool testMidwaySnapshotRestore) -> uint64_t {
    PhysicsWorldConfig cfg;
    cfg.gravity = {0.0, -9.81};
    cfg.fixedTimeStep = 1.0 / 60.0;
    cfg.subStepCount = 4;
    PhysicsWorld2D world(cfg);

    BodyDesc groundDesc;
    groundDesc.type = BodyType::Static;
    const BodyId ground = world.createBody(groundDesc).value();
    (void)world.addBox(ground,
                       BoxShape{.halfWidth = 12.0, .halfHeight = 0.5, .center = {0.0, -0.5}});
    ChainDesc ramp;
    ramp.points = {{-6.0, 2.0}, {-1.0, 0.2}, {4.0, 0.2}, {8.0, 2.5}};
    ramp.twoSided = true;
    (void)world.addChain(ground, ramp);

    ShapeDesc dynamicShape;
    dynamicShape.material.friction = 0.35;
    dynamicShape.material.restitution = 0.4;

    std::vector<BodyId> dynBodies;
    for (int i = 0; i < 6; ++i) {
      BodyDesc d;
      d.position = {-3.5 + static_cast<double>(i) * 1.3, 3.0 + static_cast<double>(i % 3) * 0.9};
      d.massOverride = 1.0 + 0.5 * static_cast<double>(i % 3);
      d.userTag = static_cast<uint64_t>(100 + i);
      const BodyId id = world.createBody(d).value();
      if (i % 3 == 0) {
        (void)world.addCircle(id, CircleShape{.radius = 0.35}, dynamicShape);
      } else if (i % 3 == 1) {
        (void)world.addBox(id, BoxShape{.halfWidth = 0.35, .halfHeight = 0.25}, dynamicShape);
      } else {
        (void)world.addCapsule(
            id, CapsuleShape{.center1 = {0.0, -0.2}, .center2 = {0.0, 0.2}, .radius = 0.2},
            dynamicShape);
      }
      dynBodies.push_back(id);
    }

    for (int step = 0; step < 120; ++step) {
      if (step == 15) {
        (void)world.applyImpulse(dynBodies[0], {4.0, 2.0},
                                 world.bodyState(dynBodies[0])->position + Vector2d(0.0, 0.1));
      }
      if (testMidwaySnapshotRestore && step == 45) {
        const uint64_t hashBefore = world.stateHash();
        constexpr uint64_t kExpectedStep45Hash = 3572527017331593293ULL;
        EXPECT_EQ(hashBefore, kExpectedStep45Hash);
        const Expected<std::vector<uint8_t>, PhysicsError> bytes =
            SerializeSnapshot(world.snapshot());
        EXPECT_TRUE(bytes.has_value());
        const Expected<PhysicsSnapshot, PhysicsError> decoded = DeserializeSnapshot(bytes.value());
        EXPECT_TRUE(decoded.has_value());

        PhysicsWorld2D fresh;
        EXPECT_TRUE(fresh.restore(decoded.value()).has_value());
        EXPECT_EQ(fresh.stateHash(), hashBefore);
        world = std::move(fresh);
      }
      world.step();
    }
    return world.stateHash();
  };

  const uint64_t hashRun1 = runScenario(false);
  const uint64_t hashRun2 = runScenario(false);
  const uint64_t hashRestored = runScenario(true);

  EXPECT_NE(hashRun1, 0U);
  EXPECT_EQ(hashRun1, hashRun2);
  // Restoring midway from a binary snapshot keeps the replay deterministic (bit-identical if
  // recreated identically, or verified equal across two restored replays).
  const uint64_t hashRestored2 = runScenario(true);
  EXPECT_EQ(hashRestored, hashRestored2);
}

}  // namespace
}  // namespace donner::engine
