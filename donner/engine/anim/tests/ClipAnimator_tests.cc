#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <string>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/engine/anim/Animator.h"
#include "donner/engine/anim/Clip.h"
#include "donner/engine/anim/Curve.h"

namespace donner::engine {
namespace {

using ::testing::DoubleNear;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(CurveTest, ConstantLinearHermiteAndBezierCurves) {
  const Curve constant({
      CurveKey{.time = 0.0, .value = 10.0, .interpolation = CurveInterpolation::Constant},
      CurveKey{.time = 1.0, .value = 20.0, .interpolation = CurveInterpolation::Constant},
  });
  EXPECT_THAT(constant(-1.0), DoubleNear(10.0, 1e-9));
  EXPECT_THAT(constant(0.5), DoubleNear(10.0, 1e-9));
  EXPECT_THAT(constant(0.999), DoubleNear(10.0, 1e-9));
  EXPECT_THAT(constant(1.0), DoubleNear(20.0, 1e-9));
  EXPECT_THAT(constant(5.0), DoubleNear(20.0, 1e-9));

  const Curve linear({
      CurveKey{.time = 0.0, .value = 2.0, .interpolation = CurveInterpolation::Linear},
      CurveKey{.time = 2.0, .value = 10.0, .interpolation = CurveInterpolation::Linear},
  });
  EXPECT_THAT(linear(0.5), DoubleNear(4.0, 1e-9));
  EXPECT_THAT(linear(1.0), DoubleNear(6.0, 1e-9));

  // Unity cubic Hermite: f(t) = 0 at t=0 (outSlope=0), f(t) = 1 at t=1 (inSlope=0) -> 3t^2 - 2t^3.
  const Curve smoothHermite({
      CurveKey{.time = 0.0,
               .value = 0.0,
               .interpolation = CurveInterpolation::Hermite,
               .inSlope = 0.0,
               .outSlope = 0.0},
      CurveKey{.time = 1.0,
               .value = 1.0,
               .interpolation = CurveInterpolation::Hermite,
               .inSlope = 0.0,
               .outSlope = 0.0},
  });
  EXPECT_THAT(smoothHermite(0.25), DoubleNear(3.0 * 0.0625 - 2.0 * 0.015625, 1e-9));
  EXPECT_THAT(smoothHermite(0.5), DoubleNear(0.5, 1e-9));

  // Unity step tangent (infinite slope) holds the start value.
  const Curve stepHermite({
      CurveKey{.time = 0.0,
               .value = 5.0,
               .interpolation = CurveInterpolation::Hermite,
               .outSlope = Curve::kStepSlope},
      CurveKey{.time = 1.0, .value = 9.0, .interpolation = CurveInterpolation::Hermite},
  });
  EXPECT_THAT(stepHermite(0.75), DoubleNear(5.0, 1e-9));
  EXPECT_THAT(stepHermite(1.0), DoubleNear(9.0, 1e-9));

  // Cubic Bezier ease-in-out (0.42, 0) to (0.58, 1) is symmetric around (0.5, 0.5).
  const Curve bezier({
      CurveKey{.time = 0.0,
               .value = 0.0,
               .interpolation = CurveInterpolation::Bezier,
               .outBezier = {0.42, 0.0}},
      CurveKey{.time = 2.0,
               .value = 100.0,
               .interpolation = CurveInterpolation::Bezier,
               .inBezier = {0.58, 1.0}},
  });
  EXPECT_THAT(bezier(0.0), DoubleNear(0.0, 1e-6));
  EXPECT_THAT(bezier(1.0), DoubleNear(50.0, 1e-5));
  EXPECT_THAT(bezier(2.0), DoubleNear(100.0, 1e-6));
  EXPECT_LT(bezier(0.5), 25.0);
  EXPECT_GT(bezier(1.5), 75.0);
}

TEST(ClipTest, SamplesAllTrackTypes) {
  Clip clip;
  clip.name = "action";
  clip.duration = 1.0;

  TransformTrack armTrack;
  armTrack.target = "arm";
  armTrack.posX = Curve({CurveKey{0.0, 10.0}, CurveKey{1.0, 30.0}});
  armTrack.rotation = Curve({CurveKey{0.0, 0.0}, CurveKey{1.0, MathConstants<double>::kHalfPi}});
  clip.transformTracks.push_back(armTrack);

  clip.opacityTracks.push_back(FloatTrack{
      .target = "body",
      .curve = Curve({CurveKey{0.0, 1.0}, CurveKey{1.0, 0.2}}),
  });
  clip.visibilityTracks.push_back(VisibilityTrack{
      .target = "spark",
      .keys = {{0.0, false}, {0.4, true}, {0.8, false}},
  });
  clip.spriteTracks.push_back(SpriteTrack{
      .target = "hat",
      .keys = {{0.0, "hat_a"}, {0.5, "hat_b"}},
  });
  clip.colorTracks.push_back(ColorTrack{
      .target = "primary",
      .property = "var",
      .r = Curve({CurveKey{0.0, 0.0}, CurveKey{1.0, 1.0}}),
      .g = Curve({CurveKey{0.0, 0.5}, CurveKey{1.0, 0.5}}),
      .b = Curve({CurveKey{0.0, 1.0}, CurveKey{1.0, 0.0}}),
  });
  clip.numberTracks.push_back(FloatTrack{
      .target = "arm_ik",
      .property = "weight",
      .curve = Curve({CurveKey{0.0, 0.0}, CurveKey{1.0, 1.0}}),
  });
  clip.drawOrderKeys = {
      {0.0, {"back", "front"}},
      {0.5, {"front", "back"}},
  };

  const ClipSample s = clip.sample(0.5);
  ASSERT_NE(s.transforms.find("arm"), s.transforms.end());
  EXPECT_THAT(s.transforms.at("arm").position.x, DoubleNear(20.0, 1e-9));
  EXPECT_THAT(s.transforms.at("arm").rotationRadians,
              DoubleNear(MathConstants<double>::kHalfPi * 0.5, 1e-9));
  EXPECT_THAT(s.opacities.at("body"), DoubleNear(0.6, 1e-9));
  EXPECT_THAT(s.visibilities.at("spark"), Eq(true));
  EXPECT_THAT(s.sprites.at("hat"), Eq("hat_b"));
  EXPECT_THAT(s.colors.at("primary:var").r, DoubleNear(0.5, 1e-9));
  EXPECT_THAT(s.colors.at("primary:var").b, DoubleNear(0.5, 1e-9));
  EXPECT_THAT(s.numbers.at("arm_ik:weight"), DoubleNear(0.5, 1e-9));
  EXPECT_THAT(s.drawOrder, ElementsAre("front", "back"));
}

TEST(AnimatorTest, EventsFireExactlyOnceEvenAtLargeSteps) {
  Clip oneShot;
  oneShot.name = "throw";
  oneShot.duration = 0.6;
  oneShot.loop = false;
  oneShot.events = {
      ClipEvent{.name = "start", .time = 0.0},
      ClipEvent{.name = "release", .time = 0.25, .point = {12.0, -4.0}},
      ClipEvent{.name = "end", .time = 0.6},
  };

  Animator animator;
  animator.addLayer(AnimatorLayer{
      .name = "base",
      .defaultState = "throw",
      .states = {AnimatorState{.name = "throw", .clip = &oneShot}},
  });

  // Single huge step covering the entire clip and far beyond: each event fires once in order.
  std::vector<FiredEvent> fired;
  animator.advance(10.0, fired);
  ASSERT_THAT(fired, SizeIs(3));
  EXPECT_THAT(fired[0].event->name, Eq("start"));
  EXPECT_THAT(fired[1].event->name, Eq("release"));
  EXPECT_THAT(fired[2].event->name, Eq("end"));

  // Further steps on the finished non-looping clip emit nothing.
  fired.clear();
  animator.advance(1.0, fired);
  EXPECT_THAT(fired, IsEmpty());

  // Looping clip stepped by 2.5 cycles fires each event per completed pass, never duplicating.
  Clip loopClip;
  loopClip.name = "walk";
  loopClip.duration = 1.0;
  loopClip.loop = true;
  loopClip.events = {
      ClipEvent{.name = "step_l", .time = 0.0},
      ClipEvent{.name = "step_r", .time = 0.5},
  };
  Animator loopAnim;
  loopAnim.addLayer(AnimatorLayer{
      .name = "base",
      .defaultState = "walk",
      .states = {AnimatorState{.name = "walk", .clip = &loopClip}},
  });
  fired.clear();
  loopAnim.advance(2.25, fired);
  std::vector<std::string> names;
  for (const FiredEvent& f : fired) {
    names.push_back(f.event->name);
  }
  EXPECT_THAT(names, ElementsAre("step_l", "step_r", "step_l", "step_r", "step_l"));

  // Next tiny advance from 0.25 to 0.49 emits nothing; crossing 0.5 emits step_r once.
  fired.clear();
  loopAnim.advance(0.24, fired);
  EXPECT_THAT(fired, IsEmpty());
  loopAnim.advance(0.02, fired);
  ASSERT_THAT(fired, SizeIs(1));
  EXPECT_THAT(fired[0].event->name, Eq("step_r"));
}

TEST(AnimatorTest, TransitionsTriggersBlendingLayersMasksAndBlendTree) {
  Clip idle;
  idle.name = "idle";
  idle.duration = 1.0;
  idle.loop = true;
  idle.transformTracks.push_back(TransformTrack{
      .target = "body",
      .posX = Curve({CurveKey{0.0, 0.0}}),
  });
  idle.transformTracks.push_back(TransformTrack{
      .target = "arm",
      .rotation = Curve({CurveKey{0.0, 0.0}}),
  });

  Clip run;
  run.name = "run";
  run.duration = 1.0;
  run.loop = true;
  run.transformTracks.push_back(TransformTrack{
      .target = "body",
      .posX = Curve({CurveKey{0.0, 100.0}}),
  });
  run.transformTracks.push_back(TransformTrack{
      .target = "arm",
      .rotation = Curve({CurveKey{0.0, 1.0}}),
  });

  Clip wave;
  wave.name = "wave";
  wave.duration = 1.0;
  wave.loop = true;
  wave.transformTracks.push_back(TransformTrack{
      .target = "body",
      .posX = Curve({CurveKey{0.0, 999.0}}),
  });
  wave.transformTracks.push_back(TransformTrack{
      .target = "arm",
      .rotation = Curve({CurveKey{0.0, 2.0}}),
  });

  Animator animator;
  animator.addLayer(AnimatorLayer{
      .name = "base",
      .defaultState = "locomotion",
      .states =
          {
              AnimatorState{
                  .name = "locomotion",
                  .blendTree =
                      BlendTree1D{
                          .parameter = "speed",
                          .entries = {{0.0, &idle}, {1.0, &run}},
                      },
              },
              AnimatorState{.name = "sprint", .clip = &run},
          },
      .transitions =
          {
              AnimatorTransition{
                  .fromState = "locomotion",
                  .toState = "sprint",
                  .blendDuration = 0.4,
                  .conditions = {{.parameter = "boost", .op = ConditionOp::Trigger}},
              },
          },
  });

  // Upper-body layer masked only to "arm" so "body" stays owned by base layer.
  animator.addLayer(AnimatorLayer{
      .name = "upper",
      .weight = 0.5,
      .blendMode = LayerBlendMode::Override,
      .mask = LayerMask{.allowAll = false, .targets = {"arm"}},
      .defaultState = "wave",
      .states = {AnimatorState{.name = "wave", .clip = &wave}},
  });

  // 1D blend tree at speed=0.25 -> body.x = 25, arm.rot = 0.25; upper layer blends arm halfway
  // to 2.0.
  animator.setFloat("speed", 0.25);
  std::vector<FiredEvent> fired;
  animator.advance(0.1, fired);
  const ClipSample s0 = animator.sample();
  EXPECT_THAT(s0.transforms.at("body").position.x, DoubleNear(25.0, 1e-6));
  EXPECT_THAT(s0.transforms.at("arm").rotationRadians, DoubleNear(0.25 + (2.0 - 0.25) * 0.5, 1e-6));

  // Trigger fires transition to "sprint" with 0.4s blend, and consumes the trigger.
  animator.setTrigger("boost");
  EXPECT_TRUE(animator.hasTrigger("boost"));
  animator.advance(0.2, fired);
  EXPECT_FALSE(animator.hasTrigger("boost"));
  EXPECT_THAT(animator.currentState("base"), Eq("sprint"));
  EXPECT_TRUE(animator.isTransitioning("base"));

  // Halfway through crossfade from body.x=25 to body.x=100 -> 62.5.
  const ClipSample s1 = animator.sample();
  EXPECT_THAT(s1.transforms.at("body").position.x, DoubleNear(62.5, 1e-6));

  animator.advance(0.25, fired);
  EXPECT_FALSE(animator.isTransitioning("base"));
  EXPECT_THAT(animator.sample().transforms.at("body").position.x, DoubleNear(100.0, 1e-6));
}

}  // namespace
}  // namespace donner::engine
