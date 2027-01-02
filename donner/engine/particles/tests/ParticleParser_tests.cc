#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>

#include "donner/base/ParseWarningSink.h"
#include "donner/engine/particles/ParticleJson.h"
#include "donner/engine/particles/ParticleSvgAttributes.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::engine {
namespace {

using ::testing::DoubleNear;
using ::testing::Eq;
using ::testing::SizeIs;

TEST(ParticleParserTest, ParsesFullJsonEffectWithModulesAndSubEmitters) {
  constexpr std::string_view kJson = R"({
    "emitters": [
      {
        "name": "main",
        "duration": 2.5,
        "loop": false,
        "prewarm": false,
        "delay": [0.1, 0.2],
        "rate": 30,
        "rateOverDistance": 5,
        "bursts": [
          {"time": 0.0, "count": 15},
          {"time": 1.0, "minCount": 5, "maxCount": 10, "cycles": 2, "interval": 0.25, "probability": 0.9}
        ],
        "shape": {"type": "circleEdge", "radius": 24, "arc": 180, "randomDirection": 0.2},
        "startLifetime": [0.5, 1.0],
        "startSpeed": -12.0,
        "startSize": {"min": 0.5, "max": 1.5},
        "startRotation": [0.0, 6.283185],
        "startColor": {"min": "#ff0000ff", "max": "#ffff00ff"},
        "gravity": [0, 98.1],
        "space": "local",
        "maxParticles": 200,
        "seed": 12345,
        "velocityOverLifetime": {"x": 5, "y": -10, "radial": 2, "space": "world"},
        "limitVelocityOverLifetime": {"limit": 20, "dampen": 0.25},
        "sizeOverLifetime": {"curve": [[0, 1], [1, 0]], "multiplier": 1.5},
        "rotationOverLifetime": 3.14159,
        "colorOverLifetime": {"stops": [{"time": 0, "color": "#ffffffff"}, {"time": 1, "color": "#ffffff00"}]},
        "noise": {"strength": 8, "frequency": 0.5, "scrollSpeed": 1.0, "octaves": 2},
        "textureSheet": {"tilesX": 2, "tilesY": 2, "cycles": 1},
        "trails": {"ratio": 0.5, "lifetime": 0.4, "minVertexDistance": 3, "maxPointsPerParticle": 16},
        "subEmitters": [{"trigger": "death", "emitter": "sparks", "count": 3, "inheritColor": true}],
        "renderMode": "stretchedBillboard",
        "velocityScale": 0.1,
        "lengthScale": 2.0,
        "blendMode": "additive",
        "visual": {"shape": "star", "baseRadius": 6}
      }
    ],
    "subEmitters": [
      {
        "name": "sparks",
        "duration": 0.5,
        "loop": false,
        "maxParticles": 100,
        "rate": 0
      }
    ]
  })";

  const auto effect = ParseParticleEffectJson(kJson);
  ASSERT_TRUE(effect.has_value()) << effect.error();
  ASSERT_THAT(effect->emitters, SizeIs(1));
  ASSERT_THAT(effect->subEmitters, SizeIs(1));

  const EmitterDescription& e = effect->emitters[0];
  EXPECT_THAT(e.name, Eq("main"));
  EXPECT_THAT(e.duration, DoubleNear(2.5, 1e-9));
  EXPECT_FALSE(e.loop);
  EXPECT_THAT(e.space, Eq(SimulationSpace::Local));
  EXPECT_THAT(e.maxParticles, Eq(200u));
  EXPECT_THAT(e.seed, Eq(12345u));
  EXPECT_THAT(e.emission.bursts, SizeIs(2));
  EXPECT_THAT(e.shape.type, Eq(ShapeType::CircleEdge));
  EXPECT_THAT(e.shape.arcDegrees, DoubleNear(180.0, 1e-9));
  EXPECT_TRUE(e.velocityOverLifetime.enabled);
  EXPECT_TRUE(e.limitVelocityOverLifetime.enabled);
  EXPECT_THAT(e.limitVelocityOverLifetime.dampen, DoubleNear(0.25, 1e-9));
  EXPECT_TRUE(e.sizeOverLifetime.enabled);
  EXPECT_TRUE(e.rotationOverLifetime.enabled);
  EXPECT_TRUE(e.colorOverLifetime.enabled);
  EXPECT_TRUE(e.noise.enabled);
  EXPECT_THAT(e.noise.octaves, Eq(2u));
  EXPECT_TRUE(e.textureSheet.enabled);
  EXPECT_THAT(e.textureSheet.tilesX, Eq(2u));
  EXPECT_TRUE(e.trails.enabled);
  EXPECT_THAT(e.subEmitters, SizeIs(1));
  EXPECT_THAT(e.renderMode, Eq(RenderMode::StretchedBillboard));
  EXPECT_THAT(e.blendMode, Eq(BlendMode::Additive));
  EXPECT_THAT(e.visual.builtinShape, Eq(BuiltinShapeKind::Star));
}

TEST(ParticleParserTest, RejectsMalformedJsonAndLimitViolations) {
  EXPECT_FALSE(ParseParticleEffectJson("").has_value());
  EXPECT_FALSE(ParseParticleEffectJson("{invalid}").has_value());
  EXPECT_FALSE(ParseParticleEffectJson("{\"duration\": 1.0} trailing").has_value());
  EXPECT_FALSE(ParseParticleEffectJson("{\"duration\": -1.0}").has_value());
  EXPECT_FALSE(ParseParticleEffectJson("{\"duration\": 1e999}").has_value());

  // Lone UTF-16 surrogate rejected.
  EXPECT_FALSE(ParseParticleEffectJson("{\"name\": \"\\uD800\"}").has_value());

  // Exceeding maxParticles limit refused rather than clamped.
  const auto overParticles = ParseParticleEffectJson("{\"maxParticles\": 99999999}");
  ASSERT_FALSE(overParticles.has_value());
  EXPECT_THAT(overParticles.error().code, Eq(ParticleError::Code::LimitExceeded));

  // Deep nesting rejected without stack recursion.
  std::string deep(ParticleLimits::kMaxJsonDepth + 5, '[');
  deep.append(ParticleLimits::kMaxJsonDepth + 5, ']');
  const auto deepRes = ParseParticleEffectJson(deep);
  ASSERT_FALSE(deepRes.has_value());
  EXPECT_THAT(deepRes.error().code, Eq(ParticleError::Code::LimitExceeded));

  // Oversized byte input rejected immediately.
  std::string huge(ParticleLimits::kMaxJsonBytes + 1, ' ');
  const auto hugeRes = ParseParticleEffectJson(huge);
  ASSERT_FALSE(hugeRes.has_value());
  EXPECT_THAT(hugeRes.error().code, Eq(ParticleError::Code::LimitExceeded));

  // Unknown sub-emitter name rejected during validation.
  const auto missingSub = ParseParticleEffectJson(R"({
    "subEmitters": [{"trigger": "death", "emitter": "does_not_exist"}]
  })");
  EXPECT_FALSE(missingSub.has_value());
}

TEST(ParticleParserTest, ParsesSvgNamespacedAttributes) {
  constexpr std::string_view kSvg = R"(
    <svg xmlns="http://www.w3.org/2000/svg"
         xmlns:particles="https://donnersvg.com/ns/particles"
         width="200" height="200">
      <defs>
        <circle id="spark" r="4" fill="white" />
      </defs>
      <g id="burst_emitter"
         particles:duration="1.5"
         particles:loop="false"
         particles:delay="0.05"
         particles:rate="0"
         particles:bursts="0:12;0.5:4..8"
         particles:shape="cone"
         particles:shape-radius="10"
         particles:shape-angle="30"
         particles:start-lifetime="0.4..0.8"
         particles:start-speed="30..60"
         particles:start-size="1.2"
         particles:start-color="#ffaa00..#ff3300"
         particles:gravity="0,120"
         particles:space="world"
         particles:max-particles="64"
         particles:seed="99"
         particles:blend="additive"
         particles:size-over-lifetime="0:1,1:0"
         particles:color-over-lifetime="#ffffffff@0,#ff000000@1"
         particles:rotation-over-lifetime="1.5"
         particles:limit-velocity="40,0.2"
         particles:noise="5,0.25,0.5"
         particles:texture-sheet="4x2"
         particles:trails="true"
         particles:visual="#spark" />
    </svg>
  )";

  ParseWarningSink warnings;
  auto parsedSvg = svg::parser::SVGParser::ParseSVG(kSvg, warnings);
  ASSERT_FALSE(parsedSvg.hasError());

  const auto effect = ParseEffectFromSvgDocument(parsedSvg.result());
  ASSERT_TRUE(effect.has_value()) << effect.error();
  ASSERT_THAT(effect->emitters, SizeIs(1));

  const EmitterDescription& e = effect->emitters[0];
  EXPECT_THAT(e.name, Eq("burst_emitter"));
  EXPECT_THAT(e.duration, DoubleNear(1.5, 1e-9));
  EXPECT_FALSE(e.loop);
  EXPECT_THAT(e.emission.bursts, SizeIs(2));
  EXPECT_THAT(e.emission.bursts[0].minCount, Eq(12u));
  EXPECT_THAT(e.emission.bursts[1].minCount, Eq(4u));
  EXPECT_THAT(e.emission.bursts[1].maxCount, Eq(8u));
  EXPECT_THAT(e.shape.type, Eq(ShapeType::Cone));
  EXPECT_THAT(e.shape.angleDegrees, DoubleNear(30.0, 1e-9));
  EXPECT_THAT(e.gravity.y, DoubleNear(120.0, 1e-9));
  EXPECT_THAT(e.maxParticles, Eq(64u));
  EXPECT_THAT(e.seed, Eq(99u));
  EXPECT_THAT(e.blendMode, Eq(BlendMode::Additive));
  EXPECT_TRUE(e.sizeOverLifetime.enabled);
  EXPECT_TRUE(e.colorOverLifetime.enabled);
  EXPECT_TRUE(e.rotationOverLifetime.enabled);
  EXPECT_TRUE(e.limitVelocityOverLifetime.enabled);
  EXPECT_TRUE(e.noise.enabled);
  EXPECT_TRUE(e.textureSheet.enabled);
  EXPECT_THAT(e.textureSheet.tilesX, Eq(4u));
  EXPECT_THAT(e.textureSheet.tilesY, Eq(2u));
  EXPECT_TRUE(e.trails.enabled);
  EXPECT_THAT(e.visual.kind, Eq(VisualKind::SvgElementRef));
  EXPECT_THAT(e.visual.svgHref, Eq("#spark"));
}

TEST(ParticleParserTest, RejectsInvalidSvgAttributeValues) {
  constexpr std::string_view kBadSvg = R"(
    <svg xmlns="http://www.w3.org/2000/svg"
         xmlns:particles="https://donnersvg.com/ns/particles">
      <g particles:max-particles="99999999" />
    </svg>
  )";

  ParseWarningSink warnings;
  auto parsedSvg = svg::parser::SVGParser::ParseSVG(kBadSvg, warnings);
  ASSERT_FALSE(parsedSvg.hasError());

  const auto effect = ParseEffectFromSvgDocument(parsedSvg.result());
  ASSERT_FALSE(effect.has_value());
  EXPECT_THAT(effect.error().code, Eq(ParticleError::Code::LimitExceeded));
}

}  // namespace
}  // namespace donner::engine
