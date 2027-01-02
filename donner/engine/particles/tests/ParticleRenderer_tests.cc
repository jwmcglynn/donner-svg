#include "donner/engine/particles/ParticleRenderer.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <iostream>

#include "donner/base/ParseWarningSink.h"
#include "donner/engine/particles/ParticlePreview.h"
#include "donner/engine/particles/ParticleSimulator.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"

namespace donner::engine {
namespace {

using ::testing::Eq;
using ::testing::Ge;
using ::testing::Gt;

std::size_t CountNonBackgroundPixels(const svg::RendererBitmap& bitmap, css::RGBA bg) {
  std::size_t count = 0;
  for (int y = 0; y < bitmap.dimensions.y; ++y) {
    const std::uint8_t* row = bitmap.pixels.data() + static_cast<std::size_t>(y) * bitmap.rowBytes;
    for (int x = 0; x < bitmap.dimensions.x; ++x) {
      const std::uint8_t* px = row + static_cast<std::size_t>(x) * 4u;
      if (px[0] != bg.r || px[1] != bg.g || px[2] != bg.b || px[3] != bg.a) {
        ++count;
      }
    }
  }
  return count;
}

svg::ImageResource MakeCheckerSpriteSheet(int tilesX, int tilesY, int tileSize) {
  svg::ImageResource img;
  img.width = tilesX * tileSize;
  img.height = tilesY * tileSize;
  img.data.assign(static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height) * 4u,
                  0u);
  for (int ty = 0; ty < tilesY; ++ty) {
    for (int tx = 0; tx < tilesX; ++tx) {
      const std::uint8_t r = static_cast<std::uint8_t>(80 + tx * 80);
      const std::uint8_t g = static_cast<std::uint8_t>(80 + ty * 80);
      for (int y = 0; y < tileSize; ++y) {
        for (int x = 0; x < tileSize; ++x) {
          const int px = tx * tileSize + x;
          const int py = ty * tileSize + y;
          const std::size_t idx =
              (static_cast<std::size_t>(py) * static_cast<std::size_t>(img.width) +
               static_cast<std::size_t>(px)) *
              4u;
          img.data[idx + 0] = r;
          img.data[idx + 1] = g;
          img.data[idx + 2] = 240;
          img.data[idx + 3] = 255;
        }
      }
    }
  }
  return img;
}

TEST(ParticleRendererTest, DomUsePoolReusesElementsAndRenders) {
  EmitterDescription e;
  e.duration = 0.5;
  e.loop = false;
  e.maxParticles = 64;
  e.startLifetime = MinMaxCurve::Constant(0.2);
  e.startSpeed = MinMaxCurve::Constant(30.0);
  e.emission.rateOverTime = MinMaxCurve::Constant(0.0);
  e.emission.bursts.push_back(Burst{.time = 0.0, .minCount = 20, .maxCount = 20});
  e.shape.type = ShapeType::Circle;
  e.shape.radius = 10.0;
  e.blendMode = BlendMode::Additive;
  e.visual.baseRadius = 5.0;

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  ASSERT_TRUE(sys.has_value());
  sys->setEmitterTransform(Transform2d::Translate(64.0, 64.0));

  svg::SVGDocument doc;
  doc.setCanvasSize(128, 128);
  DomParticleRenderer domRenderer(doc);

  sys->stepFixed(0.05);
  domRenderer.sync(*sys);
  EXPECT_THAT(domRenderer.pooledUseElementCount(), Eq(20u));
  EXPECT_THAT(domRenderer.visibleUseElementCount(), Eq(20u));

  svg::Renderer renderer;
  renderer.draw(doc);
  const svg::RendererBitmap snap = renderer.takeSnapshot();
  EXPECT_THAT(CountNonBackgroundPixels(snap, css::RGBA(0, 0, 0, 0)), Gt(50u));

  // After all particles die, pool retains the 20 <use> elements hidden instead of reallocating.
  sys->stepFixed(0.3);
  domRenderer.sync(*sys);
  EXPECT_THAT(domRenderer.pooledUseElementCount(), Eq(20u));
  EXPECT_THAT(domRenderer.visibleUseElementCount(), Eq(0u));
}

TEST(ParticleRendererTest, DirectRendererDrawsSvgRefSpritesAndTrails) {
  constexpr std::string_view kSvg = R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="128" height="128">
      <defs>
        <path id="gem" d="M 0 -6 L 5 0 L 0 6 L -5 0 Z" />
      </defs>
    </svg>
  )";
  ParseWarningSink warnings;
  auto parsedDoc = svg::parser::SVGParser::ParseSVG(kSvg, warnings);
  ASSERT_FALSE(parsedDoc.hasError());

  // Emitter 0: SVG #gem ref + trails. Emitter 1: 200 sprite particles (> kMaximumImageDraws=128).
  EmitterDescription vecEmitter;
  vecEmitter.name = "gems";
  vecEmitter.maxParticles = 32;
  vecEmitter.startLifetime = MinMaxCurve::Constant(1.0);
  vecEmitter.startSpeed = MinMaxCurve::Constant(40.0);
  vecEmitter.emission.rateOverTime = MinMaxCurve::Constant(0.0);
  vecEmitter.emission.bursts.push_back(Burst{.time = 0.0, .minCount = 8, .maxCount = 8});
  vecEmitter.trails.enabled = true;
  vecEmitter.trails.minVertexDistance = 2.0;
  vecEmitter.visual.kind = VisualKind::SvgElementRef;
  vecEmitter.visual.svgHref = "#gem";

  EmitterDescription spriteEmitter;
  spriteEmitter.name = "sprites";
  spriteEmitter.maxParticles = 256;
  spriteEmitter.startLifetime = MinMaxCurve::Constant(1.0);
  spriteEmitter.startSpeed = MinMaxCurve::Constant(25.0);
  spriteEmitter.emission.rateOverTime = MinMaxCurve::Constant(0.0);
  spriteEmitter.emission.bursts.push_back(Burst{.time = 0.0, .minCount = 200, .maxCount = 200});
  spriteEmitter.shape.type = ShapeType::Circle;
  spriteEmitter.shape.radius = 25.0;
  spriteEmitter.textureSheet.enabled = true;
  spriteEmitter.textureSheet.tilesX = 2;
  spriteEmitter.textureSheet.tilesY = 2;
  spriteEmitter.blendMode = BlendMode::Additive;
  spriteEmitter.visual.kind = VisualKind::Sprite;
  spriteEmitter.visual.baseRadius = 4.0;

  ParticleEffectDescription effect;
  effect.emitters.push_back(vecEmitter);
  effect.emitters.push_back(spriteEmitter);

  auto sys = ParticleSystem::Create(effect);
  ASSERT_TRUE(sys.has_value());
  sys->setEmitterTransform(Transform2d::Translate(64.0, 64.0));
  sys->stepFixed(0.2);

  DirectParticleRenderer directRenderer;
  directRenderer.setSourceDocument(&parsedDoc.result());
  directRenderer.setSpriteImage(1, MakeCheckerSpriteSheet(2, 2, 8));

  svg::Renderer renderer;
  const svg::RenderViewport viewport{.size = Vector2d(128.0, 128.0), .devicePixelRatio = 1.0};
  DirectRenderOptions opts;
  opts.backgroundColor = css::RGBA(10, 10, 15, 255);
  directRenderer.draw(renderer, *sys, viewport, opts);

  const svg::RendererBitmap snap = renderer.takeSnapshot();
  EXPECT_THAT(CountNonBackgroundPixels(snap, *opts.backgroundColor), Gt(200u));
}

TEST(ParticleRendererTest, PreviewStripRendersBothModesAndEnforcesLimits) {
  const ParticleEffectDescription effect = MakeDefaultPreviewEffect();

  ParticlePreviewOptions opts;
  opts.frameCount = 4;
  opts.frameWidth = 64;
  opts.frameHeight = 64;
  opts.durationSeconds = 0.6;
  opts.seedOverride = 77;
  opts.renderMode = PreviewRenderMode::Direct;

  const auto directStripA = RenderParticlePreviewStrip(effect, opts);
  const auto directStripB = RenderParticlePreviewStrip(effect, opts);
  ASSERT_TRUE(directStripA.has_value()) << directStripA.error();
  ASSERT_TRUE(directStripB.has_value()) << directStripB.error();
  EXPECT_THAT(directStripA->width, Eq(256u));
  EXPECT_THAT(directStripA->height, Eq(64u));
  EXPECT_THAT(directStripA->rgba, Eq(directStripB->rgba));

  opts.renderMode = PreviewRenderMode::Dom;
  const auto domStrip = RenderParticlePreviewStrip(effect, opts);
  ASSERT_TRUE(domStrip.has_value()) << domStrip.error();
  EXPECT_THAT(domStrip->width, Eq(256u));
  EXPECT_THAT(domStrip->height, Eq(64u));

  // Limit violation refused before allocating.
  ParticlePreviewOptions badOpts = opts;
  badOpts.frameCount = ParticleLimits::kMaxPreviewFrames + 1;
  const auto badStrip = RenderParticlePreviewStrip(effect, badOpts);
  ASSERT_FALSE(badStrip.has_value());
  EXPECT_THAT(badStrip.error().code, Eq(ParticleError::Code::LimitExceeded));
}

TEST(ParticleRendererTest, Benchmark1000ParticlesDomVsDirect) {
  EmitterDescription e;
  e.duration = 2.0;
  e.loop = true;
  e.maxParticles = 1000;
  e.seed = 2027;
  e.startLifetime = MinMaxCurve::Constant(5.0);
  e.startSpeed = MinMaxCurve::Between(20.0, 120.0);
  e.startSize = MinMaxCurve::Between(0.5, 1.5);
  e.startColor = MinMaxGradient::Between(ParticleColor(1.0f, 0.8f, 0.2f, 0.9f),
                                         ParticleColor(0.2f, 0.6f, 1.0f, 0.9f));
  e.emission.rateOverTime = MinMaxCurve::Constant(0.0);
  e.emission.bursts.push_back(Burst{.time = 0.0, .minCount = 1000, .maxCount = 1000});
  e.shape.type = ShapeType::Circle;
  e.shape.radius = 40.0;
  e.visual.builtinShape = BuiltinShapeKind::Circle;
  e.visual.baseRadius = 3.0;

  auto sys = ParticleSystem::Create(ParticleEffectDescription::FromEmitter(e));
  ASSERT_TRUE(sys.has_value());
  sys->setEmitterTransform(Transform2d::Translate(128.0, 128.0));
  sys->stepFixed(0.25);
  ASSERT_THAT(sys->activeParticleCount(), Eq(1000u));

  // Measure DOM <use>-pool sync + render (warm pool first, then measure steady-state frame).
  svg::SVGDocument doc;
  doc.setCanvasSize(256, 256);
  DomParticleRenderer domRenderer(doc);
  svg::Renderer domBackend;
  domRenderer.sync(*sys);
  domBackend.draw(doc);

  constexpr int kDomFrames = 3;
  const auto domStart = std::chrono::steady_clock::now();
  for (int i = 0; i < kDomFrames; ++i) {
    sys->step(ParticleSystem::kDefaultFixedTimestep);
    domRenderer.sync(*sys);
    domBackend.draw(doc);
  }
  const auto domEnd = std::chrono::steady_clock::now();
  const double domMsPerFrame =
      std::chrono::duration<double, std::milli>(domEnd - domStart).count() / kDomFrames;

  // Measure Direct RendererInterface path (steady-state frames).
  DirectParticleRenderer directRenderer;
  svg::Renderer directBackend;
  const svg::RenderViewport viewport{.size = Vector2d(256.0, 256.0), .devicePixelRatio = 1.0};
  directRenderer.draw(directBackend, *sys, viewport);

  constexpr int kDirectFrames = 10;
  const auto directStart = std::chrono::steady_clock::now();
  for (int i = 0; i < kDirectFrames; ++i) {
    sys->step(ParticleSystem::kDefaultFixedTimestep);
    directRenderer.draw(directBackend, *sys, viewport);
  }
  const auto directEnd = std::chrono::steady_clock::now();
  const double directMsPerFrame =
      std::chrono::duration<double, std::milli>(directEnd - directStart).count() / kDirectFrames;

  std::cout << "[BENCHMARK 1000 PARTICLES] DOM <use> pool: " << domMsPerFrame
            << " ms/frame | Direct RendererInterface: " << directMsPerFrame << " ms/frame\n";

  const svg::RendererBitmap directSnap = directBackend.takeSnapshot();
  EXPECT_THAT(CountNonBackgroundPixels(directSnap, css::RGBA(0, 0, 0, 0)), Ge(500u));
}

}  // namespace
}  // namespace donner::engine
