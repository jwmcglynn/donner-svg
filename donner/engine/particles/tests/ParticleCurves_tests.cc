#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>

#include "donner/engine/particles/ParticleTypes.h"

namespace donner::engine {
namespace {

using ::testing::DoubleNear;
using ::testing::Eq;
using ::testing::FloatNear;

TEST(ParticleCurvesTest, LinearCurveEvaluatesAndClamps) {
  const AnimationCurve curve = AnimationCurve::Linear(2.0, 10.0);
  ASSERT_TRUE(curve.validate().has_value());
  EXPECT_THAT(curve.evaluate(-0.5), DoubleNear(2.0, 1e-9));
  EXPECT_THAT(curve.evaluate(0.0), DoubleNear(2.0, 1e-9));
  EXPECT_THAT(curve.evaluate(0.25), DoubleNear(4.0, 1e-9));
  EXPECT_THAT(curve.evaluate(0.5), DoubleNear(6.0, 1e-9));
  EXPECT_THAT(curve.evaluate(1.0), DoubleNear(10.0, 1e-9));
  EXPECT_THAT(curve.evaluate(1.5), DoubleNear(10.0, 1e-9));
}

TEST(ParticleCurvesTest, HermiteCubicCurveUsesTangents) {
  AnimationCurve curve;
  curve.keys = {
      CurveKeyframe{
          .time = 0.0, .value = 1.0, .inTangent = -2.0, .outTangent = -2.0, .linear = false},
      CurveKeyframe{
          .time = 1.0, .value = 0.0, .inTangent = 0.0, .outTangent = 0.0, .linear = false},
  };
  ASSERT_TRUE(curve.validate().has_value());
  EXPECT_THAT(curve.evaluate(0.0), DoubleNear(1.0, 1e-9));
  // At t=0.5: h00=0.5, h10=0.125, h01=0.5, h11=-0.125 -> 0.5*1 + 0.125*(-2) = 0.25.
  EXPECT_THAT(curve.evaluate(0.5), DoubleNear(0.25, 1e-9));
  EXPECT_THAT(curve.evaluate(1.0), DoubleNear(0.0, 1e-9));
}

TEST(ParticleCurvesTest, CurveValidationRejectsUnsortedNonFiniteAndOverLimit) {
  AnimationCurve unsorted;
  unsorted.keys = {
      CurveKeyframe{.time = 0.7, .value = 1.0},
      CurveKeyframe{.time = 0.3, .value = 2.0},
  };
  EXPECT_FALSE(unsorted.validate().has_value());

  AnimationCurve nanCurve;
  nanCurve.keys = {CurveKeyframe{.time = 0.0, .value = std::numeric_limits<double>::quiet_NaN()}};
  EXPECT_FALSE(nanCurve.validate().has_value());

  AnimationCurve hugeCurve;
  for (std::size_t i = 0; i <= ParticleLimits::kMaxCurveKeys; ++i) {
    hugeCurve.keys.push_back(CurveKeyframe{
        .time = static_cast<double>(i) / static_cast<double>(ParticleLimits::kMaxCurveKeys),
        .value = 1.0,
    });
  }
  const auto res = hugeCurve.validate();
  ASSERT_FALSE(res.has_value());
  EXPECT_THAT(res.error().code, Eq(ParticleError::Code::LimitExceeded));
}

TEST(ParticleCurvesTest, MinMaxCurveAllModes) {
  EXPECT_THAT(MinMaxCurve::Constant(7.5).evaluate(0.3, 0.8), DoubleNear(7.5, 1e-9));
  EXPECT_THAT(MinMaxCurve::Between(2.0, 6.0).evaluate(0.5, 0.25), DoubleNear(3.0, 1e-9));

  const MinMaxCurve scaled = MinMaxCurve::FromCurve(AnimationCurve::Linear(0.0, 1.0), 3.0);
  EXPECT_THAT(scaled.evaluate(0.5, 0.0), DoubleNear(1.5, 1e-9));

  const MinMaxCurve betweenCurves = MinMaxCurve::BetweenCurves(
      AnimationCurve::Constant(1.0), AnimationCurve::Linear(1.0, 3.0), 2.0);
  // At t=0.5, min=1.0, max=2.0, lerp=0.5 -> 1.5 * 2.0 = 3.0.
  EXPECT_THAT(betweenCurves.evaluate(0.5, 0.5), DoubleNear(3.0, 1e-9));
}

TEST(ParticleCurvesTest, ColorHexAndGradientIndependentAlpha) {
  const auto hex = ParticleColor::FromHex("#336699cc");
  ASSERT_TRUE(hex.has_value());
  EXPECT_THAT(hex->toRgba(), Eq(css::RGBA(0x33, 0x66, 0x99, 0xcc)));
  EXPECT_FALSE(ParticleColor::FromHex("ff0000").has_value());
  EXPECT_FALSE(ParticleColor::FromHex("#12345").has_value());

  ColorGradient grad;
  grad.colorKeys = {
      ColorKey{.time = 0.0, .r = 1.0f, .g = 0.0f, .b = 0.0f},
      ColorKey{.time = 1.0, .r = 0.0f, .g = 0.0f, .b = 1.0f},
  };
  grad.alphaKeys = {
      AlphaKey{.time = 0.0, .alpha = 0.0f},
      AlphaKey{.time = 0.5, .alpha = 1.0f},
      AlphaKey{.time = 1.0, .alpha = 0.0f},
  };
  ASSERT_TRUE(grad.validate().has_value());

  const ParticleColor mid = grad.evaluate(0.5);
  EXPECT_THAT(mid.r, FloatNear(0.5f, 1e-5f));
  EXPECT_THAT(mid.g, FloatNear(0.0f, 1e-5f));
  EXPECT_THAT(mid.b, FloatNear(0.5f, 1e-5f));
  EXPECT_THAT(mid.a, FloatNear(1.0f, 1e-5f));

  const ParticleColor end = grad.evaluate(1.0);
  EXPECT_THAT(end.b, FloatNear(1.0f, 1e-5f));
  EXPECT_THAT(end.a, FloatNear(0.0f, 1e-5f));
}

TEST(ParticleCurvesTest, MinMaxGradientAllModes) {
  const ParticleColor red(1.0f, 0.0f, 0.0f, 1.0f);
  const ParticleColor blue(0.0f, 0.0f, 1.0f, 0.5f);

  const MinMaxGradient twoColors = MinMaxGradient::Between(red, blue);
  const ParticleColor mid = twoColors.evaluate(0.0, 0.5);
  EXPECT_THAT(mid.r, FloatNear(0.5f, 1e-5f));
  EXPECT_THAT(mid.b, FloatNear(0.5f, 1e-5f));
  EXPECT_THAT(mid.a, FloatNear(0.75f, 1e-5f));

  const MinMaxGradient twoGrads =
      MinMaxGradient::BetweenGradients(ColorGradient::Solid(red), ColorGradient::Solid(blue));
  const ParticleColor blended = twoGrads.evaluate(0.25, 0.5);
  EXPECT_THAT(blended.r, FloatNear(0.5f, 1e-5f));
  EXPECT_THAT(blended.b, FloatNear(0.5f, 1e-5f));
}

}  // namespace
}  // namespace donner::engine
