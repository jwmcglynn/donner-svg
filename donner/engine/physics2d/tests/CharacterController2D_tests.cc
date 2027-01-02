#include "donner/engine/physics2d/CharacterController2D.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>

namespace donner::engine {
namespace {

constexpr double kDt = 1.0 / 60.0;
constexpr uint64_t kSolidBit = 1ULL << 0;
constexpr uint64_t kOneWayBit = 1ULL << 1;

BodyId AddStaticBox(PhysicsWorld2D& world, Vector2d center, double halfWidth, double halfHeight,
                    double angle = 0.0, uint64_t categoryBits = kSolidBit) {
  BodyDesc desc;
  desc.type = BodyType::Static;
  desc.position = center;
  desc.angle = angle;
  const BodyId id = world.createBody(desc).value();
  ShapeDesc shape;
  shape.filter.categoryBits = categoryBits;
  shape.filter.maskBits = ~uint64_t{0};
  EXPECT_TRUE(world.addBox(id, BoxShape{.halfWidth = halfWidth, .halfHeight = halfHeight}, shape)
                  .has_value());
  return id;
}

TEST(CharacterController2DTests, LandsOnFlatGroundAndAcceleratesToRunSpeed) {
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 20.0, 0.5);

  CharacterConfig2D cfg;
  CharacterController2D controller(cfg, {0.0, 2.0});
  ASSERT_TRUE(controller.attachKinematicBody(world).has_value());

  // Fall onto ground.
  for (int i = 0; i < 60; ++i) {
    controller.update(world, kDt, CharacterInput2D{});
  }
  EXPECT_TRUE(controller.state().grounded);
  EXPECT_NEAR(controller.state().position.y, 0.5 * cfg.height + cfg.skinWidth, 0.03);

  // Run right until reaching maxRunSpeed.
  CharacterInput2D runRight;
  runRight.moveX = 1.0;
  for (int i = 0; i < 30; ++i) {
    controller.update(world, kDt, runRight);
  }
  EXPECT_TRUE(controller.state().grounded);
  EXPECT_NEAR(controller.state().velocity.x, cfg.maxRunSpeed, 1e-3);
  EXPECT_GT(controller.state().position.x, 1.5);

  // Attached kinematic body stays synced with controller position.
  const std::optional<BodyState> attached = world.bodyState(controller.state().attachedBody);
  ASSERT_TRUE(attached.has_value());
  EXPECT_NEAR(attached->position.x, controller.state().position.x, 1e-4);
  EXPECT_NEAR(attached->position.y, controller.state().position.y, 1e-4);
}

TEST(CharacterController2DTests, ClimbsWalkableSlopeAndSlidesOffSteepSlope) {
  PhysicsWorld2D world;
  AddStaticBox(world, {-5.0, -0.5}, 10.0, 0.5);

  // 30-degree walkable ramp starting near x = 0 rising to the right.
  constexpr double kWalkableAngle = 0.5235987755982988;  // 30 degrees.
  AddStaticBox(world, {4.0, 1.8}, 5.0, 0.25, kWalkableAngle);

  CharacterConfig2D cfg;
  CharacterController2D controller(cfg, {-1.0, 0.9});
  for (int i = 0; i < 20; ++i) {
    controller.update(world, kDt, CharacterInput2D{});
  }
  ASSERT_TRUE(controller.state().grounded);
  const double startY = controller.state().position.y;

  CharacterInput2D runRight;
  runRight.moveX = 1.0;
  bool sawSlope = false;
  for (int i = 0; i < 60; ++i) {
    controller.update(world, kDt, runRight);
    if (controller.state().onSlope) {
      sawSlope = true;
    }
  }
  EXPECT_TRUE(sawSlope);
  EXPECT_TRUE(controller.state().grounded);
  EXPECT_GT(controller.state().position.y, startY + 1.2);

  // Steep 65-degree ramp should NOT be walkable.
  PhysicsWorld2D steepWorld;
  constexpr double kSteepAngle = 1.1344640137963142;  // 65 degrees.
  AddStaticBox(steepWorld, {0.0, 0.0}, 4.0, 0.25, kSteepAngle);
  CharacterController2D steepCtrl(cfg, {0.0, 2.0});
  for (int i = 0; i < 40; ++i) {
    steepCtrl.update(steepWorld, kDt, CharacterInput2D{});
  }
  EXPECT_FALSE(steepCtrl.state().grounded);
}

TEST(CharacterController2DTests, ClimbsStepsWithinStepHeightAndStopsAtTallWall) {
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 10.0, 0.5);
  // Step riser of 0.25 m (<= stepHeight 0.35 m) starting at x = 1.0.
  AddStaticBox(world, {3.0, 0.125}, 2.0, 0.125);
  // Tall wall of 1.2 m (> stepHeight 0.35 m) starting at x = 5.0.
  AddStaticBox(world, {5.5, 0.6}, 0.5, 0.6);

  CharacterConfig2D cfg;
  cfg.stepHeight = 0.35;
  CharacterController2D controller(cfg, {-0.5, 0.5 * cfg.height + cfg.skinWidth});
  controller.update(world, kDt, CharacterInput2D{});
  ASSERT_TRUE(controller.state().grounded);
  const double baseY = controller.state().position.y;

  CharacterInput2D runRight;
  runRight.moveX = 1.0;
  bool climbedStep = false;
  bool hitTallWall = false;
  for (int i = 0; i < 90; ++i) {
    controller.update(world, kDt, runRight);
    if (controller.state().steppedUpThisStep) {
      climbedStep = true;
    }
    if (controller.state().hitWall && controller.state().position.x > 4.0) {
      hitTallWall = true;
    }
  }

  EXPECT_TRUE(climbedStep);
  EXPECT_NEAR(controller.state().position.y, baseY + 0.25, 0.04);
  EXPECT_TRUE(hitTallWall);
  EXPECT_LT(controller.state().position.x, 5.0);
}

TEST(CharacterController2DTests, CoyoteTimeAllowsJumpShortlyAfterLeavingLedge) {
  PhysicsWorld2D world;
  // Ledge ending at x = 0.0.
  AddStaticBox(world, {-5.0, -0.5}, 5.0, 0.5);

  CharacterConfig2D cfg;
  cfg.coyoteTimeSeconds = 0.12;
  CharacterController2D controller(cfg, {-0.2, 0.5 * cfg.height + cfg.skinWidth});
  controller.update(world, kDt, CharacterInput2D{});
  ASSERT_TRUE(controller.state().grounded);

  // Walk right off the ledge.
  CharacterInput2D walkRight;
  walkRight.moveX = 1.0;
  int airborneSteps = 0;
  for (int i = 0; i < 60 && airborneSteps < 3; ++i) {
    controller.update(world, kDt, walkRight);
    if (!controller.state().grounded) {
      ++airborneSteps;
    }
  }
  ASSERT_FALSE(controller.state().grounded);
  ASSERT_EQ(airborneSteps, 3);  // 0.05 s < 0.12 s coyote window.

  CharacterInput2D jump;
  jump.jumpPressed = true;
  jump.jumpHeld = true;
  controller.update(world, kDt, jump);
  EXPECT_TRUE(controller.state().jumpedThisStep);
  EXPECT_GT(controller.state().velocity.y, cfg.jumpSpeed * 0.8);

  // Verify coyote jump is denied once coyote window expires.
  CharacterController2D late(cfg, {-0.2, 0.5 * cfg.height + cfg.skinWidth});
  late.update(world, kDt, CharacterInput2D{});
  airborneSteps = 0;
  for (int i = 0; i < 60 && airborneSteps < 12; ++i) {
    late.update(world, kDt, walkRight);
    if (!late.state().grounded) {
      ++airborneSteps;
    }
  }
  ASSERT_FALSE(late.state().grounded);
  late.update(world, kDt, jump);
  EXPECT_FALSE(late.state().jumpedThisStep);
}

TEST(CharacterController2DTests, JumpBufferTriggersJumpOnLanding) {
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 10.0, 0.5);

  CharacterConfig2D cfg;
  cfg.jumpBufferSeconds = 0.15;
  // Start slightly above ground while falling.
  CharacterController2D controller(cfg, {0.0, 0.5 * cfg.height + 0.35});
  ASSERT_TRUE(controller.setVelocity({0.0, -6.0}).has_value());

  // Press jump while still airborne (~3 frames before touchdown).
  CharacterInput2D pressJump;
  pressJump.jumpPressed = true;
  pressJump.jumpHeld = true;
  controller.update(world, kDt, pressJump);
  EXPECT_FALSE(controller.state().jumpedThisStep);

  // Hold jump while landing; buffered jump must fire right after touching ground.
  CharacterInput2D holdJump;
  holdJump.jumpHeld = true;
  bool bufferedJumpFired = false;
  for (int i = 0; i < 15; ++i) {
    controller.update(world, kDt, holdJump);
    if (controller.state().jumpedThisStep) {
      bufferedJumpFired = true;
      break;
    }
  }
  EXPECT_TRUE(bufferedJumpFired);
  EXPECT_GT(controller.state().velocity.y, cfg.jumpSpeed * 0.8);
}

TEST(CharacterController2DTests, VariableJumpHeightShortHopVsFullHold) {
  // Hand calculation for full jump:
  //   v0 = 10.0 m/s, g = 25.0 m/s^2 -> apex height h = v0^2 / (2*g) = 100 / 50 = 2.0 m.
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 10.0, 0.5);

  CharacterConfig2D cfg;
  cfg.jumpSpeed = 10.0;
  cfg.gravity = 25.0;
  cfg.jumpCutMultiplier = 0.5;
  cfg.jumpReleaseGravityMultiplier = 2.0;

  auto measureJumpGain = [&](int holdTicks) -> double {
    CharacterController2D c(cfg, {0.0, 0.5 * cfg.height + cfg.skinWidth});
    c.update(world, kDt, CharacterInput2D{});
    const double startY = c.state().position.y;
    double maxY = startY;
    for (int i = 0; i < 60; ++i) {
      CharacterInput2D in;
      in.jumpPressed = (i == 0);
      in.jumpHeld = (i < holdTicks);
      c.update(world, kDt, in);
      maxY = std::max(maxY, c.state().position.y);
    }
    return maxY - startY;
  };

  const double fullHeight = measureJumpGain(60);
  const double shortHeight = measureJumpGain(2);

  EXPECT_NEAR(fullHeight, 2.0, 0.12);
  EXPECT_LT(shortHeight, fullHeight * 0.55);
  EXPECT_GT(shortHeight, 0.3);
}

TEST(CharacterController2DTests, OneWayPlatformPassUpLandOnTopAndDropThrough) {
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 10.0, 0.5, 0.0, kSolidBit);
  // One-way platform top at y = 2.0 (center y = 1.9, halfHeight = 0.1).
  const BodyId oneWay = AddStaticBox(world, {0.0, 1.9}, 5.0, 0.1, 0.0, kOneWayBit);

  CharacterConfig2D cfg;
  cfg.jumpSpeed = 12.5;
  cfg.gravity = 25.0;
  CharacterController2D controller(cfg, {0.0, 0.5 * cfg.height + cfg.skinWidth});
  controller.update(world, kDt, CharacterInput2D{});
  ASSERT_TRUE(controller.state().grounded);

  // Jump upward from underneath the one-way platform.
  for (int i = 0; i < 70; ++i) {
    CharacterInput2D in;
    in.jumpPressed = (i == 0);
    in.jumpHeld = true;
    controller.update(world, kDt, in);
  }

  // Must have passed through from below and landed cleanly on top of the one-way platform at y
  // = 2.0.
  EXPECT_TRUE(controller.state().grounded);
  EXPECT_EQ(controller.state().groundBody, oneWay);
  EXPECT_NEAR(controller.state().position.y, 2.0 + 0.5 * cfg.height + cfg.skinWidth, 0.04);

  // Request drop-through and fall back onto the main solid floor at y = 0.0.
  for (int i = 0; i < 60; ++i) {
    CharacterInput2D in;
    in.dropThrough = (i == 0);
    controller.update(world, kDt, in);
  }
  EXPECT_TRUE(controller.state().grounded);
  EXPECT_NE(controller.state().groundBody, oneWay);
  EXPECT_NEAR(controller.state().position.y, 0.5 * cfg.height + cfg.skinWidth, 0.04);
}

TEST(CharacterController2DTests, RidesHorizontalAndVerticalMovingPlatform) {
  PhysicsWorldConfig worldCfg;
  worldCfg.fixedTimeStep = kDt;
  PhysicsWorld2D world(worldCfg);

  BodyDesc platDesc;
  platDesc.type = BodyType::Kinematic;
  platDesc.position = {0.0, 0.0};
  platDesc.linearVelocity = {3.0, 1.5};
  const BodyId platform = world.createBody(platDesc).value();
  ShapeDesc platShape;
  platShape.filter.categoryBits = kSolidBit;
  ASSERT_TRUE(world.addBox(platform, BoxShape{.halfWidth = 2.0, .halfHeight = 0.25}, platShape)
                  .has_value());

  CharacterConfig2D cfg;
  CharacterController2D controller(cfg, {0.0, 0.25 + 0.5 * cfg.height + cfg.skinWidth});
  controller.update(world, kDt, CharacterInput2D{});
  ASSERT_TRUE(controller.state().grounded);
  ASSERT_EQ(controller.state().groundBody, platform);

  const Vector2d startCharPos = controller.state().position;
  const Vector2d startPlatPos = world.bodyState(platform)->position;

  // Step both world and character for 1.0 second (60 ticks).
  // Expected displacement: dx = 3.0 m, dy = 1.5 m.
  for (int i = 0; i < 60; ++i) {
    world.step();
    controller.update(world, kDt, CharacterInput2D{});
  }

  const Vector2d platDelta = world.bodyState(platform)->position - startPlatPos;
  const Vector2d charDelta = controller.state().position - startCharPos;
  EXPECT_TRUE(controller.state().grounded);
  EXPECT_EQ(controller.state().groundBody, platform);
  EXPECT_NEAR(platDelta.x, 3.0, 0.05);
  EXPECT_NEAR(platDelta.y, 1.5, 0.05);
  EXPECT_NEAR(charDelta.x, platDelta.x, 0.05);
  EXPECT_NEAR(charDelta.y, platDelta.y, 0.05);
}

TEST(CharacterController2DTests, KnockbackOverridesControlForDurationThenRestores) {
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 30.0, 0.5);

  CharacterConfig2D cfg;
  cfg.knockbackDrag = 0.0;
  CharacterController2D controller(cfg, {0.0, 0.5 * cfg.height + cfg.skinWidth});
  controller.update(world, kDt, CharacterInput2D{});
  ASSERT_TRUE(controller.state().grounded);

  ASSERT_TRUE(controller.applyKnockback({-8.0, 5.0}, 0.25).has_value());
  EXPECT_TRUE(controller.isKnockedBack());

  // During 0.25 s (15 steps), player tries to hold right and jump, but knockback overrides control.
  CharacterInput2D fightBack;
  fightBack.moveX = 1.0;
  fightBack.jumpPressed = true;
  fightBack.jumpHeld = true;

  for (int i = 0; i < 14; ++i) {
    controller.update(world, kDt, fightBack);
    EXPECT_TRUE(controller.isKnockedBack());
    EXPECT_FALSE(controller.state().jumpedThisStep);
    EXPECT_NEAR(controller.state().velocity.x, -8.0, 1e-3);
  }
  EXPECT_LT(controller.state().position.x, -1.5);

  // Advance past knockback expiry; player control resumes and accelerates rightward.
  for (int i = 0; i < 30; ++i) {
    controller.update(world, kDt, fightBack);
  }
  EXPECT_FALSE(controller.isKnockedBack());
  EXPECT_GT(controller.state().velocity.x, 0.0);
}

TEST(CharacterController2DTests, DeterministicStateHashAndRestore) {
  PhysicsWorld2D world;
  AddStaticBox(world, {0.0, -0.5}, 20.0, 0.5);

  CharacterConfig2D cfg;
  CharacterController2D ctrlA(cfg, {0.0, 1.5});
  CharacterController2D ctrlB(cfg, {0.0, 1.5});

  for (int i = 0; i < 30; ++i) {
    CharacterInput2D in;
    in.moveX = (i > 10) ? 1.0 : 0.0;
    in.jumpPressed = (i == 20);
    in.jumpHeld = (i >= 20 && i < 25);
    ctrlA.update(world, kDt, in);
    ctrlB.update(world, kDt, in);
  }
  EXPECT_EQ(ctrlA.stateHash(), ctrlB.stateHash());

  const CharacterState2D saved = ctrlA.state();
  CharacterController2D restored(cfg);
  ASSERT_TRUE(restored.restoreState(saved).has_value());
  EXPECT_EQ(restored.stateHash(), ctrlA.stateHash());
}

}  // namespace
}  // namespace donner::engine
