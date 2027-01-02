#include "donner/engine/particles/ParticleSimulator.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

namespace donner::engine {
namespace {

using ::testing::DoubleNear;
using ::testing::Eq;
using ::testing::FloatNear;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::Le;
using ::testing::Lt;
using ::testing::Ne;

EmitterDescription MakeBaseEmitter() {
  EmitterDescription e;
  e.duration = 2.0;
  e.loop = true;
  e.seed = 42;
  e.maxParticles = 256;
  e.startLifetime = MinMaxCurve::Constant(1.0);
  e.startSpeed = MinMaxCurve::Constant(20.0);
  e.startSize = MinMaxCurve::Constant(1.0);
  e.emission.rateOverTime = MinMaxCurve::Constant(0.0);
  return e;
}

TEST(ParticleSimulatorTest, DeterministicSeedAndFixedStepReplay) {
  EmitterDescription e = MakeBaseEmitter();
  e.emission.rateOverTime = MinMaxCurve::Constant(30.0);
  e.startLifetime = MinMaxCurve::Between(0.4, 0.9);
  e.startSpeed = MinMaxCurve::Between(10.0, 50.0);
  e.startRotation = MinMaxCurve::Between(0.0, 6.283185);
  e.shape.type = ShapeType::Circle;
  e.shape.radius = 12.0;
  e.noise.enabled = true;
  e.noise.strength = MinMaxCurve::Constant(6.0);
  e.noise.frequency = 0.2;
  e.noise.octaves = 2;

  auto sysA = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  auto sysB = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  ASSERT_TRUE(sysA.has_value());
  ASSERT_TRUE(sysB.has_value());

  sysA->stepFixed(0.5);
  // Step B with smaller chunks summing to the exact same 30 fixed ticks.
  for (int i = 0; i < 30; ++i) {
    sysB->stepFixed(ParticleSystem::kDefaultFixedTimestep);
  }
  EXPECT_THAT(sysA->activeParticleCount(), Gt(0u));
  EXPECT_THAT(sysA->activeParticleCount(), Eq(sysB->activeParticleCount()));
  EXPECT_THAT(sysA->stateHash(), Eq(sysB->stateHash()));

  // Restarting with a different seed yields a different trajectory hash.
  sysB->restart(999);
  sysB->stepFixed(0.5);
  EXPECT_THAT(sysB->stateHash(), Ne(sysA->stateHash()));

  // Restarting with the original seed reproduces the exact state hash.
  sysB->restart(42);
  sysB->stepFixed(0.5);
  EXPECT_THAT(sysB->stateHash(), Eq(sysA->stateHash()));
}

TEST(ParticleSimulatorTest, MultiBurstsCyclesAndDelay) {
  EmitterDescription e = MakeBaseEmitter();
  e.loop = false;
  e.duration = 2.0;
  e.startDelay = MinMaxCurve::Constant(0.25);
  e.startLifetime = MinMaxCurve::Constant(5.0);
  e.emission.bursts = {
      Burst{.time = 0.0, .minCount = 10, .maxCount = 10, .cycles = 1},
      Burst{.time = 0.5, .minCount = 5, .maxCount = 5, .cycles = 2, .interval = 0.25},
  };

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  ASSERT_TRUE(sys.has_value());

  // During start delay (t = 0.2s), no particles spawn.
  sys->stepFixed(0.2);
  EXPECT_THAT(sys->activeParticleCount(), Eq(0u));

  // Just after delay finishes (t = 0.3s), burst 0 (10 particles) fires.
  sys->stepFixed(0.1);
  EXPECT_THAT(sys->activeParticleCount(), Eq(10u));

  // After t = 0.25 + 0.5 = 0.75s, first cycle of burst 1 (+5 -> 15) fires.
  sys->stepFixed(0.5);
  EXPECT_THAT(sys->activeParticleCount(), Eq(15u));

  // After t = 0.25 + 0.75 = 1.0s, second cycle of burst 1 (+5 -> 20) fires.
  sys->stepFixed(0.3);
  EXPECT_THAT(sys->activeParticleCount(), Eq(20u));
}

TEST(ParticleSimulatorTest, RespectsMaxParticleCap) {
  EmitterDescription e = MakeBaseEmitter();
  e.maxParticles = 15;
  e.startLifetime = MinMaxCurve::Constant(10.0);
  e.emission.bursts.push_back(Burst{.time = 0.0, .minCount = 50, .maxCount = 50});

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  ASSERT_TRUE(sys.has_value());
  sys->step(0.1);
  EXPECT_THAT(sys->activeParticleCount(), Eq(15u));

  // Manual emit also cannot exceed maxParticles.
  sys->emit(100);
  EXPECT_THAT(sys->activeParticleCount(), Eq(15u));
}

TEST(ParticleSimulatorTest, AllShapesRespectGeometryBounds) {
  // CircleEdge with radius=20, speed=0 -> all particles sit on r=20.
  {
    EmitterDescription e = MakeBaseEmitter();
    e.startSpeed = MinMaxCurve::Constant(0.0);
    e.shape.type = ShapeType::CircleEdge;
    e.shape.radius = 20.0;
    e.shape.arcDegrees = 180.0;
    auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
    ASSERT_TRUE(sys.has_value());
    sys->emit(32);
    for (const ParticleInstance& p : sys->particles()) {
      EXPECT_THAT(p.position.length(), DoubleNear(20.0, 1e-6));
      EXPECT_THAT(p.position.y, Ge(-1e-6));
    }
  }

  // Box of 10x4 -> all particles inside [-5,5] x [-2,2].
  {
    EmitterDescription e = MakeBaseEmitter();
    e.startSpeed = MinMaxCurve::Constant(0.0);
    e.shape.type = ShapeType::Box;
    e.shape.boxSize = Vector2d(10.0, 4.0);
    auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
    ASSERT_TRUE(sys.has_value());
    sys->emit(32);
    for (const ParticleInstance& p : sys->particles()) {
      EXPECT_THAT(std::abs(p.position.x), Le(5.0 + 1e-6));
      EXPECT_THAT(std::abs(p.position.y), Le(2.0 + 1e-6));
    }
  }

  // Edge with radius=15 -> y==0 and |x|<=15.
  {
    EmitterDescription e = MakeBaseEmitter();
    e.startSpeed = MinMaxCurve::Constant(0.0);
    e.shape.type = ShapeType::Edge;
    e.shape.radius = 15.0;
    auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
    ASSERT_TRUE(sys.has_value());
    sys->emit(32);
    for (const ParticleInstance& p : sys->particles()) {
      EXPECT_THAT(p.position.y, DoubleNear(0.0, 1e-9));
      EXPECT_THAT(std::abs(p.position.x), Le(15.0 + 1e-6));
    }
  }

  // Cone pointing upward (-Y) with half-angle 20 deg -> all velocities have y < 0.
  {
    EmitterDescription e = MakeBaseEmitter();
    e.startSpeed = MinMaxCurve::Constant(10.0);
    e.shape.type = ShapeType::Cone;
    e.shape.radius = 4.0;
    e.shape.angleDegrees = 20.0;
    auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
    ASSERT_TRUE(sys.has_value());
    sys->emit(32);
    for (const ParticleInstance& p : sys->particles()) {
      EXPECT_THAT(p.velocity.y, Lt(0.0));
      EXPECT_THAT(p.velocity.length(), DoubleNear(10.0, 1e-6));
    }
  }
}

TEST(ParticleSimulatorTest, OverLifetimeModulesGravityLimitVelocityAndTextureSheet) {
  EmitterDescription e = MakeBaseEmitter();
  e.startLifetime = MinMaxCurve::Constant(1.0);
  e.startSpeed = MinMaxCurve::Constant(100.0);
  e.startSize = MinMaxCurve::Constant(2.0);
  e.shape.type = ShapeType::Edge;
  e.shape.radius = 0.0;
  e.gravity = Vector2d(0.0, 10.0);
  e.limitVelocityOverLifetime.enabled = true;
  e.limitVelocityOverLifetime.limit = MinMaxCurve::Constant(10.0);
  e.limitVelocityOverLifetime.dampen = 0.5;
  e.sizeOverLifetime.enabled = true;
  e.sizeOverLifetime.curve = MinMaxCurve::FromCurve(AnimationCurve::Linear(1.0, 0.0));
  e.rotationOverLifetime.enabled = true;
  e.rotationOverLifetime.angularVelocity = MinMaxCurve::Constant(std::numbers::pi);
  e.colorOverLifetime.enabled = true;
  e.colorOverLifetime.gradient = MinMaxGradient::FromGradient(ColorGradient::Linear(
      ParticleColor(1.0f, 1.0f, 1.0f, 1.0f), ParticleColor(1.0f, 0.0f, 0.0f, 0.0f)));
  e.textureSheet.enabled = true;
  e.textureSheet.tilesX = 2;
  e.textureSheet.tilesY = 2;

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  ASSERT_TRUE(sys.has_value());
  sys->emit(1);
  ASSERT_THAT(sys->activeParticleCount(), Eq(1u));
  EXPECT_THAT(sys->particles()[0].textureFrame, Eq(0u));

  sys->stepFixed(0.5);
  ASSERT_THAT(sys->activeParticleCount(), Eq(1u));
  const ParticleInstance& p = sys->particles()[0];
  // Speed should have damped well below initial 100 toward 10.
  EXPECT_THAT(p.velocity.length(), Lt(20.0));
  // Size at t=0.5 of 1.0s lifetime: 2.0 * 0.5 = 1.0.
  EXPECT_THAT(p.size, DoubleNear(1.0, 0.05));
  // Rotation at t=0.5 with omega=pi: ~pi/2.
  EXPECT_THAT(p.rotation, DoubleNear(std::numbers::pi * 0.5, 0.1));
  // Alpha at t=0.5: ~0.5.
  EXPECT_THAT(p.color.a, FloatNear(0.5f, 0.05f));
  // Texture sheet at t=0.5 of 4 tiles -> tile 2.
  EXPECT_THAT(p.textureFrame, Eq(2u));
}

TEST(ParticleSimulatorTest, WorldVsLocalSpaceAndRateOverDistance) {
  EmitterDescription worldEmitter = MakeBaseEmitter();
  worldEmitter.space = SimulationSpace::World;
  worldEmitter.startSpeed = MinMaxCurve::Constant(0.0);
  worldEmitter.emission.rateOverDistance = MinMaxCurve::Constant(0.5);

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(worldEmitter));
  ASSERT_TRUE(sys.has_value());
  sys->setEmitterTransform(Transform2d::Translate(10.0, 0.0));
  sys->step(0.016);
  sys->emit(1);
  ASSERT_THAT(sys->activeParticleCount(), Eq(1u));
  const Vector2d firstPos = sys->particleWorldPosition(sys->particles()[0]);
  EXPECT_THAT(firstPos.x, DoubleNear(10.0, 1e-6));

  // Move emitter by 20 units -> spawns 10 distance particles, old particle stays at x=10.
  sys->setEmitterTransform(Transform2d::Translate(30.0, 0.0));
  sys->step(0.016);
  EXPECT_THAT(sys->particleWorldPosition(sys->particles()[0]).x, DoubleNear(10.0, 1e-6));
  EXPECT_THAT(sys->activeParticleCount(), Eq(11u));

  // Local space particle moves with emitter transform.
  EmitterDescription localEmitter = MakeBaseEmitter();
  localEmitter.space = SimulationSpace::Local;
  localEmitter.startSpeed = MinMaxCurve::Constant(0.0);
  auto localSys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(localEmitter));
  ASSERT_TRUE(localSys.has_value());
  localSys->setEmitterTransform(Transform2d::Translate(10.0, 5.0));
  localSys->emit(1);
  localSys->setEmitterTransform(Transform2d::Translate(50.0, 25.0));
  EXPECT_THAT(localSys->particleWorldPosition(localSys->particles()[0]).x, DoubleNear(50.0, 1e-6));
  EXPECT_THAT(localSys->particleWorldPosition(localSys->particles()[0]).y, DoubleNear(25.0, 1e-6));
}

TEST(ParticleSimulatorTest, SubEmittersAndTrails) {
  EmitterDescription parent = MakeBaseEmitter();
  parent.name = "parent";
  parent.startLifetime = MinMaxCurve::Constant(0.2);
  parent.startSpeed = MinMaxCurve::Constant(60.0);
  parent.shape.type = ShapeType::Edge;
  parent.shape.radius = 0.0;
  parent.trails.enabled = true;
  parent.trails.minVertexDistance = 2.0;
  parent.trails.lifetime = MinMaxCurve::Constant(1.0);
  parent.trails.dieWithParticles = false;
  parent.trails.maxPointsPerParticle = 8;
  parent.subEmitters.push_back(SubEmitterEntry{
      .trigger = SubEmitterTrigger::Death,
      .emitterName = "child",
      .emitProbability = 1.0,
      .inheritPosition = true,
      .inheritColor = true,
      .emitCount = 4,
  });

  EmitterDescription child = MakeBaseEmitter();
  child.name = "child";
  child.startLifetime = MinMaxCurve::Constant(1.0);
  child.maxParticles = 64;

  ParticleEffectDescription effect;
  effect.emitters.push_back(parent);
  effect.subEmitters.push_back(child);

  auto sys = ParticleSystem::Create(effect);
  ASSERT_TRUE(sys.has_value());
  sys->emit(1, 0);
  sys->stepFixed(0.15);

  // Parent is still alive and has recorded trail points.
  ASSERT_THAT(sys->trails().size(), Eq(1u));
  EXPECT_THAT(sys->trails()[0].points.size(), Gt(1u));
  EXPECT_THAT(sys->trails()[0].points.size(), Le(8u));
  EXPECT_THAT(sys->activeParticleCount(1), Eq(0u));

  // Step past parent lifetime -> parent dies and triggers 4 child particles.
  sys->stepFixed(0.15);
  EXPECT_THAT(sys->activeParticleCount(0), Eq(0u));
  EXPECT_THAT(sys->activeParticleCount(1), Eq(4u));
}

TEST(ParticleSimulatorTest, PrewarmLifecycleStopAndInwardNegativeSpeed) {
  EmitterDescription prewarmed = MakeBaseEmitter();
  prewarmed.duration = 0.5;
  prewarmed.loop = true;
  prewarmed.prewarm = true;
  prewarmed.emission.rateOverTime = MinMaxCurve::Constant(40.0);
  prewarmed.shape.type = ShapeType::CircleEdge;
  prewarmed.shape.radius = 30.0;
  prewarmed.startSpeed = MinMaxCurve::Constant(-20.0);
  prewarmed.startLifetime = MinMaxCurve::Constant(0.4);

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(prewarmed));
  ASSERT_TRUE(sys.has_value());
  EXPECT_THAT(sys->activeParticleCount(), Gt(0u));
  EXPECT_THAT(sys->elapsedTime(), DoubleNear(0.0, 1e-9));

  // Negative speed on CircleEdge moves particles inward (radius < 30 after living).
  bool foundInward = false;
  for (const ParticleInstance& p : sys->particles()) {
    if (p.age > 0.05 && p.position.length() < 29.5) {
      foundInward = true;
      break;
    }
  }
  EXPECT_TRUE(foundInward);

  // stop(false) keeps live particles simulating until they expire.
  sys->stop(false);
  EXPECT_FALSE(sys->isPlaying());
  EXPECT_TRUE(sys->isAlive());
  sys->stepFixed(0.6);
  EXPECT_THAT(sys->activeParticleCount(), Eq(0u));
  EXPECT_FALSE(sys->isAlive());

  // stop(true) clears immediately.
  sys->restart();
  EXPECT_THAT(sys->activeParticleCount(), Gt(0u));
  sys->stop(true);
  EXPECT_THAT(sys->activeParticleCount(), Eq(0u));
}

TEST(ParticleSimulatorTest, VelocityOverLifetimeBurstProbabilityLoopingAndDepthCap) {
  // VelocityOverLifetime x + y + radial.
  EmitterDescription vel = MakeBaseEmitter();
  vel.startSpeed = MinMaxCurve::Constant(0.0);
  vel.shape.type = ShapeType::Point;
  vel.velocityOverLifetime.enabled = true;
  vel.velocityOverLifetime.x = MinMaxCurve::Constant(10.0);
  vel.velocityOverLifetime.y = MinMaxCurve::Constant(-20.0);
  auto velSys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(vel));
  ASSERT_TRUE(velSys.has_value());
  velSys->emit(1);
  velSys->stepFixed(0.5);
  ASSERT_THAT(velSys->activeParticleCount(), Eq(1u));
  EXPECT_THAT(velSys->particles()[0].position.x, DoubleNear(5.0, 0.2));
  EXPECT_THAT(velSys->particles()[0].position.y, DoubleNear(-10.0, 0.2));

  // Burst probability 0 never fires; looping burst with probability 1 fires on each cycle.
  EmitterDescription loopBurst = MakeBaseEmitter();
  loopBurst.duration = 0.5;
  loopBurst.loop = true;
  loopBurst.startLifetime = MinMaxCurve::Constant(5.0);
  loopBurst.emission.bursts = {
      Burst{.time = 0.0, .minCount = 5, .maxCount = 5, .cycles = 1, .probability = 1.0},
      Burst{.time = 0.0, .minCount = 50, .maxCount = 50, .cycles = 1, .probability = 0.0},
  };
  auto burstSys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(loopBurst));
  ASSERT_TRUE(burstSys.has_value());
  burstSys->stepFixed(0.1);
  EXPECT_THAT(burstSys->activeParticleCount(), Eq(5u));
  burstSys->stepFixed(0.5);
  EXPECT_THAT(burstSys->activeParticleCount(), Eq(10u));

  // Recursive Birth sub-emitter terminates cleanly at kMaxSubEmitterDepth.
  EmitterDescription recursive = MakeBaseEmitter();
  recursive.name = "loop_sub";
  recursive.maxParticles = 100;
  recursive.subEmitters.push_back(SubEmitterEntry{
      .trigger = SubEmitterTrigger::Birth,
      .emitterName = "loop_sub",
      .emitProbability = 1.0,
      .emitCount = 1,
  });
  ParticleEffectDescription recEffect;
  recEffect.emitters.push_back(recursive);
  recEffect.subEmitters.push_back(recursive);
  auto recSys = ParticleSystem::Create(recEffect);
  ASSERT_TRUE(recSys.has_value());
  recSys->emit(1, 0);
  // 1 root (depth 0) + kMaxSubEmitterDepth chained sub-particles (depths 1..kMaxSubEmitterDepth).
  EXPECT_THAT(recSys->activeParticleCount(), Eq(1u + ParticleLimits::kMaxSubEmitterDepth));
}

}  // namespace
}  // namespace donner::engine
