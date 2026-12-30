#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/Path.h"
#include "donner/css/Color.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/lottie/LottieAnimation.h"
#include "donner/lottie/LottiePlayer.h"
#include "donner/svg/core/PreserveAspectRatio.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"

namespace donner::lottie {
namespace {

using testing::Eq;
using testing::NotNull;

void ExpectParseError(std::string_view json, LottieError::Code expected,
                      const LottieLimits& limits = {}) {
  const auto parsed = Animation::FromJson(json, limits);
  const LottieError* error = std::get_if<LottieError>(&parsed);
  ASSERT_THAT(error, NotNull()) << "Expected LottieError " << expected;
  EXPECT_EQ(error->code, expected) << error->message;
}

Animation RequireAnimation(std::string_view json, const LottieLimits& limits = {}) {
  const auto parsed = Animation::FromJson(json, limits);
  const Animation* anim = std::get_if<Animation>(&parsed);
  if (anim == nullptr) {
    ADD_FAILURE() << "Unexpected LottieError " << std::get<LottieError>(parsed).code << ": "
                  << std::get<LottieError>(parsed).message;
    return std::get<Animation>(
        Animation::FromJson(R"({"fr":30,"ip":0,"op":1,"w":1,"h":1,"layers":[]})"));
  }
  return *anim;
}

void AppendLe16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void AppendLe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

std::vector<std::uint8_t> BuildSimpleStoredDotLottie(std::string_view json) {
  const std::string manifest = R"({"animations":[{"id":"anim"}]})";
  const std::pair<std::string, std::string> files[] = {
      {"manifest.json", manifest},
      {"animations/anim.json", std::string(json)},
  };
  std::vector<std::uint8_t> archive;
  std::vector<std::uint8_t> central;
  for (const auto& [path, data] : files) {
    const std::uint32_t localOffset = static_cast<std::uint32_t>(archive.size());
    const std::uint32_t crc = static_cast<std::uint32_t>(
        crc32(crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef*>(data.data()),
              static_cast<uInt>(data.size())));
    AppendLe32(archive, 0x04034B50u);
    AppendLe16(archive, 20u);
    AppendLe16(archive, 0u);
    AppendLe16(archive, 0u);
    AppendLe16(archive, 0u);
    AppendLe16(archive, 0u);
    AppendLe32(archive, crc);
    AppendLe32(archive, static_cast<std::uint32_t>(data.size()));
    AppendLe32(archive, static_cast<std::uint32_t>(data.size()));
    AppendLe16(archive, static_cast<std::uint16_t>(path.size()));
    AppendLe16(archive, 0u);
    archive.insert(archive.end(), path.begin(), path.end());
    archive.insert(archive.end(), data.begin(), data.end());

    AppendLe32(central, 0x02014B50u);
    AppendLe16(central, 20u);
    AppendLe16(central, 20u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe32(central, crc);
    AppendLe32(central, static_cast<std::uint32_t>(data.size()));
    AppendLe32(central, static_cast<std::uint32_t>(data.size()));
    AppendLe16(central, static_cast<std::uint16_t>(path.size()));
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe32(central, 0u);
    AppendLe32(central, localOffset);
    central.insert(central.end(), path.begin(), path.end());
  }
  const std::uint32_t centralOffset = static_cast<std::uint32_t>(archive.size());
  archive.insert(archive.end(), central.begin(), central.end());
  AppendLe32(archive, 0x06054B50u);
  AppendLe16(archive, 0u);
  AppendLe16(archive, 0u);
  AppendLe16(archive, 2u);
  AppendLe16(archive, 2u);
  AppendLe32(archive, static_cast<std::uint32_t>(central.size()));
  AppendLe32(archive, centralOffset);
  AppendLe16(archive, 0u);
  return archive;
}

TEST(LottieTest, ParsesMetadataEmptySpanAndDotLottie) {
  const auto emptyResult = Animation::FromJson(std::span<const std::uint8_t>{});
  ASSERT_THAT(std::get_if<LottieError>(&emptyResult), NotNull());
  EXPECT_EQ(std::get<LottieError>(emptyResult).code, LottieError::Code::InvalidJson);

  constexpr std::string_view kJson =
      R"({"v":"5.7.4","nm":"Badge","fr":30,"ip":0,"op":60,"w":64,"h":64,"layers":[]})";
  const Animation anim = RequireAnimation(kJson);
  EXPECT_THAT(anim.name(), Eq("Badge"));
  EXPECT_THAT(anim.version(), Eq("5.7.4"));
  EXPECT_THAT(anim.width(), Eq(64.0));
  EXPECT_THAT(anim.height(), Eq(64.0));
  EXPECT_THAT(anim.frameRate(), Eq(30.0));
  EXPECT_THAT(anim.durationSeconds(), Eq(2.0));
  EXPECT_GT(anim.retainedBytes(), 0u);

  const std::vector<std::uint8_t> archive = BuildSimpleStoredDotLottie(kJson);
  EXPECT_TRUE(Animation::LooksLikeDotLottie(archive));
  const auto parsedArchive = Animation::FromBytes(archive);
  const Animation* archivedAnim = std::get_if<Animation>(&parsedArchive);
  ASSERT_THAT(archivedAnim, NotNull()) << std::get<LottieError>(parsedArchive).message;
  EXPECT_THAT(archivedAnim->name(), Eq("Badge"));
}

TEST(LottieTest, RejectsInvalidSchemaFloatOverflowCyclesAndTotalPrecompLayers) {
  ExpectParseError(R"({"w":64,"h":64})", LottieError::Code::InvalidSchema);
  ExpectParseError(R"({"fr":30,"ip":0,"op":30,"w":64,"h":64,"layers":[{"ind":1e300,"ty":3}]})",
                   LottieError::Code::InvalidSchema);

  LottieLimits smallDim;
  smallDim.maxDimension = 32.0;
  ExpectParseError(R"({"fr":30,"ip":0,"op":30,"w":64,"h":64})", LottieError::Code::LimitExceeded,
                   smallDim);

  ExpectParseError(R"({
    "fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"parent":2,"ty":3,"ip":0,"op":30},
      {"ind":2,"parent":1,"ty":3,"ip":0,"op":30}
    ]
  })",
                   LottieError::Code::CyclicParent);

  ExpectParseError(R"({
    "fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{"ind":7,"parent":7,"ty":3,"ip":0,"op":30}]
  })",
                   LottieError::Code::CyclicParent);

  LottieLimits layerLimit;
  layerLimit.maxLayers = 2u;
  ExpectParseError(R"({
    "fr":30,"ip":0,"op":30,"w":64,"h":64,
    "assets":[{"id":"p1","layers":[{"ind":1,"ty":3},{"ind":2,"ty":3}]}],
    "layers":[{"ind":3,"ty":3}]
  })",
                   LottieError::Code::LimitExceeded, layerLimit);
}

TEST(LottieTest, ParsesMaxLayerChainQuickly) {
  std::string json = R"({"fr":30,"ip":0,"op":30,"w":64,"h":64,"layers":[)";
  for (int i = 0; i < 1024; ++i) {
    if (i > 0) {
      json += ',';
    }
    json += R"({"ind":)" + std::to_string(i + 1) + R"(,"ty":3,"ip":0,"op":30)";
    if (i > 0) {
      json += R"(,"parent":)" + std::to_string(i);
    }
    json += '}';
  }
  json += "]}";
  const Animation anim = RequireAnimation(json);
  EXPECT_EQ(anim.layerCount(), 1024u);
}

TEST(LottieTest, PlayerClockAdvancesAndBoundsCompletion) {
  const Animation anim = RequireAnimation(R"({"fr":30,"ip":10,"op":70,"w":64,"h":64,"layers":[]})");
  Player player(anim);
  EXPECT_THAT(player.currentFrame(), Eq(10.0));
  EXPECT_THAT(player.durationSeconds(), Eq(2.0));

  const std::optional<double> nextTick = player.nextFrameTime(0.0);
  ASSERT_NE(nextTick, std::nullopt);
  EXPECT_GT(*nextTick, 0.0);
  EXPECT_NEAR(*nextTick, 1.0 / 30.0, 1e-9);
  EXPECT_THAT(player.nextFrameTime(std::numeric_limits<double>::quiet_NaN()), Eq(std::nullopt));

  player.setTimeSeconds(2.5);
  EXPECT_NEAR(player.currentFrame(), 25.0, 1e-6);
  EXPECT_FALSE(player.isFinishedAt(2.5));

  player.setLoop(false);
  player.setTimeSeconds(2.5);
  EXPECT_THAT(player.currentFrame(), Eq(70.0));
  EXPECT_TRUE(player.isFinishedAt(2.5));
  EXPECT_THAT(player.nextFrameTime(2.5), Eq(std::nullopt));
}

TEST(LottieTest, RendersSolidParentedRectWithZeroReadbacks) {
  constexpr std::string_view kScene = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":60,"w":64,"h":64,
    "layers":[
      {
        "ind":2,"parent":1,"ty":4,"ip":0,"op":60,"st":0,
        "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
        "shapes":[
          {"ty":"rc","p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[32,32]},"r":{"a":0,"k":0}},
          {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
        ]
      },
      {
        "ind":1,"ty":3,"ip":0,"op":60,"st":0,
        "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
      },
      {
        "ind":3,"ty":1,"sw":64,"sh":64,"sc":"#0000ff","ip":0,"op":60,"st":0,
        "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
      }
    ]
  })";
  Player player(RequireAnimation(kScene));
  const Box2d target = Box2d::WithSize(Vector2d(64.0, 64.0));
  const svg::RenderViewport viewport{.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0};

  std::unique_ptr<svg::RendererInterface> lottieRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(lottieRenderer, NotNull());
  // Drain readbacks from prior explicit snapshots on the shared backend device.
  static_cast<void>(lottieRenderer->consumeReadbackStats());
  lottieRenderer->beginFrame(viewport);
  EXPECT_TRUE(player.render(*lottieRenderer, target, svg::PreserveAspectRatio::Default()));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap actual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  std::unique_ptr<svg::RendererInterface> oracleRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(oracleRenderer, NotNull());
  oracleRenderer->beginFrame(viewport);
  svg::PaintParams bgPaint;
  bgPaint.viewBox = target;
  bgPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 255, 255)));
  oracleRenderer->setPaint(bgPaint);
  oracleRenderer->drawRect(target, svg::StrokeParams{});

  svg::PaintParams fgPaint;
  fgPaint.viewBox = target;
  fgPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
  oracleRenderer->setPaint(fgPaint);
  const Path rectPath =
      PathBuilder().addRect(Box2d(Vector2d(16.0, 16.0), Vector2d(48.0, 48.0))).build();
  svg::PathShape rectShape{.path = &rectPath};
  oracleRenderer->drawPath(rectShape, svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap expected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());

  editor::tests::CompareBitmapToBitmap(actual, expected, "lottie_solid_and_parented_rect",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(LottieTest, PreservesMixedGroupAndPaintZOrderAndEvenOddHoles) {
  constexpr std::string_view kMixedZOrder = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {
        "ind":1,"ty":4,"ip":0,"op":30,"st":0,
        "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
        "shapes":[
          {"ty":"gr","it":[
            {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[20,20]}},
            {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}},
            {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
          ]},
          {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[48,48]}},
          {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[32,32]}},
          {"ty":"fl","r":2,"c":{"a":0,"k":[0,1,0,1]},"o":{"a":0,"k":100}}
        ]
      },
      {
        "ind":2,"ty":1,"sw":64,"sh":64,"sc":"#0000ff","ip":0,"op":30,"st":0,
        "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
      }
    ]
  })";
  Player player(RequireAnimation(kMixedZOrder));
  const Box2d target = Box2d::WithSize(Vector2d(64.0, 64.0));
  const svg::RenderViewport viewport{.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0};

  std::unique_ptr<svg::RendererInterface> lottieRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(lottieRenderer, NotNull());
  static_cast<void>(lottieRenderer->consumeReadbackStats());
  lottieRenderer->beginFrame(viewport);
  EXPECT_TRUE(player.render(*lottieRenderer, target));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap actual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  std::unique_ptr<svg::RendererInterface> oracleRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(oracleRenderer, NotNull());
  oracleRenderer->beginFrame(viewport);
  svg::PaintParams bgPaint;
  bgPaint.viewBox = target;
  bgPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 255, 255)));
  oracleRenderer->setPaint(bgPaint);
  oracleRenderer->drawRect(target, svg::StrokeParams{});

  svg::PaintParams ringPaint;
  ringPaint.viewBox = target;
  ringPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 255, 0, 255)));
  oracleRenderer->setPaint(ringPaint);
  const Path ringPath = PathBuilder()
                            .addRect(Box2d(Vector2d(8.0, 8.0), Vector2d(56.0, 56.0)))
                            .addRect(Box2d(Vector2d(16.0, 16.0), Vector2d(48.0, 48.0)))
                            .build();
  svg::PathShape ringShape{.path = &ringPath, .fillRule = FillRule::EvenOdd};
  oracleRenderer->drawPath(ringShape, svg::StrokeParams{});

  svg::PaintParams centerPaint;
  centerPaint.viewBox = target;
  centerPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
  oracleRenderer->setPaint(centerPaint);
  const Path centerPath =
      PathBuilder().addRect(Box2d(Vector2d(22.0, 22.0), Vector2d(42.0, 42.0))).build();
  svg::PathShape centerShape{.path = &centerPath};
  oracleRenderer->drawPath(centerShape, svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap expected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());

  editor::tests::CompareBitmapToBitmap(actual, expected, "lottie_mixed_group_and_evenodd_hole",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(LottieTest, ClampsHugePolyStarPointsAndHonorsDrawCallLimit) {
  constexpr std::string_view kScene = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sr","sy":1,"pt":{"a":0,"k":1e20},"p":{"a":0,"k":[0,0]},"ir":{"a":0,"k":10},"or":{"a":0,"k":24}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  LottieLimits limits;
  limits.maxVerticesPerShape = 16u;
  limits.maxDrawCallsPerFrame = 0u;
  Player player(RequireAnimation(kScene, limits));
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(renderer, NotNull());
  static_cast<void>(renderer->consumeReadbackStats());
  renderer->beginFrame({.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0});
  EXPECT_FALSE(player.render(*renderer, Box2d::WithSize(Vector2d(64.0, 64.0))));
  renderer->endFrame();
  EXPECT_EQ(renderer->consumeReadbackStats().count, 0);
}

TEST(LottieTest, AppliesEnclosingPaintsToChildGroupsSkipsHiddenAndRetainsFinalFrame) {
  constexpr std::string_view kGroupPaintAndHidden = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"rc","p":{"a":0,"k":[16,16]},"s":{"a":0,"k":[20,20]}},
          {"ty":"rc","hd":true,"p":{"a":0,"k":[48,48]},"s":{"a":0,"k":[20,20]}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"gr","it":[
          {"ty":"rc","p":{"a":0,"k":[48,16]},"s":{"a":0,"k":[20,20]}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":0}}
        ]},
        {"ty":"gr","it":[
          {"ty":"rc","p":{"a":0,"k":[16,48]},"s":{"a":0,"k":[20,20]}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":50}}
        ]},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  const Box2d target = Box2d::WithSize(Vector2d(64.0, 64.0));
  const svg::RenderViewport viewport{.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0};
  Player player(RequireAnimation(kGroupPaintAndHidden));
  player.setLoop(false);
  player.setTimeSeconds(1.0);
  EXPECT_TRUE(player.isFinishedAt(1.0));

  std::unique_ptr<svg::RendererInterface> lottieRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(lottieRenderer, NotNull());
  static_cast<void>(lottieRenderer->consumeReadbackStats());
  lottieRenderer->beginFrame(viewport);
  EXPECT_TRUE(player.render(*lottieRenderer, target));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap actual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  std::unique_ptr<svg::RendererInterface> oracleRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(oracleRenderer, NotNull());
  oracleRenderer->beginFrame(viewport);
  svg::PaintParams solidRed;
  solidRed.viewBox = target;
  solidRed.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
  oracleRenderer->setPaint(solidRed);
  oracleRenderer->drawRect(Box2d(Vector2d(6.0, 6.0), Vector2d(26.0, 26.0)), svg::StrokeParams{});
  oracleRenderer->pushIsolatedLayer(0.5, svg::MixBlendMode::Normal);
  oracleRenderer->setPaint(solidRed);
  oracleRenderer->drawRect(Box2d(Vector2d(6.0, 38.0), Vector2d(26.0, 58.0)), svg::StrokeParams{});
  oracleRenderer->popIsolatedLayer();
  oracleRenderer->endFrame();
  const svg::RendererBitmap expected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());

  editor::tests::CompareBitmapToBitmap(actual, expected, "lottie_group_paint_hidden_opacity_final",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(LottieTest, HonorsOppositeShapeDirectionAndPolystarRoundness) {
  const Box2d target = Box2d::WithSize(Vector2d(64.0, 64.0));
  const svg::RenderViewport viewport{.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0};

  constexpr std::string_view kNonZeroHole = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","d":1,"p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[48,48]}},
        {"ty":"rc","d":3,"p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[24,24]}},
        {"ty":"fl","r":1,"c":{"a":0,"k":[0,1,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  std::unique_ptr<svg::RendererInterface> lottieRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(lottieRenderer, NotNull());
  static_cast<void>(lottieRenderer->consumeReadbackStats());
  lottieRenderer->beginFrame(viewport);
  EXPECT_TRUE(Player(RequireAnimation(kNonZeroHole)).render(*lottieRenderer, target));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap holeActual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  std::unique_ptr<svg::RendererInterface> oracleRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(oracleRenderer, NotNull());
  oracleRenderer->beginFrame(viewport);
  svg::PaintParams greenPaint;
  greenPaint.viewBox = target;
  greenPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 255, 0, 255)));
  oracleRenderer->setPaint(greenPaint);
  const Path innerReversed =
      PathBuilder().addRect(Box2d(Vector2d(20.0, 20.0), Vector2d(44.0, 44.0))).build().reversed();
  const Path holePath = PathBuilder()
                            .addRect(Box2d(Vector2d(8.0, 8.0), Vector2d(56.0, 56.0)))
                            .addPath(innerReversed)
                            .build();
  svg::PathShape holeShape{.path = &holePath, .fillRule = FillRule::NonZero};
  oracleRenderer->drawPath(holeShape, svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap holeExpected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());
  editor::tests::CompareBitmapToBitmap(holeActual, holeExpected, "lottie_nonzero_direction_hole",
                                       editor::tests::PixelmatchIdentityParams());

  constexpr std::string_view kRoundedStar = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sr","sy":1,"pt":{"a":0,"k":5},"p":{"a":0,"k":[0,0]},"ir":{"a":0,"k":10},"or":{"a":0,"k":24},"is":{"a":0,"k":50},"os":{"a":0,"k":50}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  lottieRenderer->beginFrame(viewport);
  EXPECT_TRUE(Player(RequireAnimation(kRoundedStar)).render(*lottieRenderer, target));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap starActual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  constexpr double kPi = 3.14159265358979323846;
  constexpr std::size_t kVertices = 10u;
  std::array<Vector2d, kVertices> pts{};
  std::array<Vector2d, kVertices> tans{};
  std::array<double, kVertices> lens{};
  for (std::size_t i = 0; i < kVertices; ++i) {
    const double a = -kPi * 0.5 + (2.0 * kPi * static_cast<double>(i)) / 10.0;
    const double r = (i % 2u == 1u) ? 10.0 : 24.0;
    pts[i] = Vector2d(32.0 + std::cos(a) * r, 32.0 + std::sin(a) * r);
    tans[i] = Vector2d(-std::sin(a), std::cos(a));
    lens[i] = (2.0 * kPi * r * 0.5 * 0.47829039) / 10.0;
  }
  PathBuilder starBuilder;
  starBuilder.moveTo(pts[0]);
  for (std::size_t i = 1; i <= kVertices; ++i) {
    const std::size_t p = i - 1u;
    const std::size_t c = i % kVertices;
    starBuilder.curveTo(pts[p] + tans[p] * lens[p], pts[c] - tans[c] * lens[c], pts[c]);
  }
  starBuilder.closePath();
  const Path starPath = starBuilder.build();
  oracleRenderer->beginFrame(viewport);
  svg::PaintParams redPaint;
  redPaint.viewBox = target;
  redPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
  oracleRenderer->setPaint(redPaint);
  svg::PathShape starShape{.path = &starPath};
  oracleRenderer->drawPath(starShape, svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap starExpected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());
  editor::tests::CompareBitmapToBitmap(starActual, starExpected, "lottie_rounded_polystar",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(LottieTest, CompositesEnclosingPaintScopesBackToFrontAndPreservesHoles) {
  const Box2d target = Box2d::WithSize(Vector2d(64.0, 64.0));
  const svg::RenderViewport viewport{.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0};

  constexpr std::string_view kScene = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[22,22]},"s":{"a":0,"k":[32,32]}},
        {"ty":"gr","it":[
          {"ty":"rc","p":{"a":0,"k":[44,44]},"s":{"a":0,"k":[24,24]}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":50}}
        ]},
        {"ty":"rc","p":{"a":0,"k":[22,22]},"s":{"a":0,"k":[14,14]}},
        {"ty":"fl","r":2,"c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  std::unique_ptr<svg::RendererInterface> lottieRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(lottieRenderer, NotNull());
  static_cast<void>(lottieRenderer->consumeReadbackStats());
  lottieRenderer->beginFrame(viewport);
  EXPECT_TRUE(Player(RequireAnimation(kScene)).render(*lottieRenderer, target));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap actual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  std::unique_ptr<svg::RendererInterface> oracleRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(oracleRenderer, NotNull());
  oracleRenderer->beginFrame(viewport);
  svg::PaintParams bluePaint;
  bluePaint.viewBox = target;
  bluePaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 255, 255)));
  oracleRenderer->pushIsolatedLayer(0.5, svg::MixBlendMode::Normal);
  oracleRenderer->setPaint(bluePaint);
  oracleRenderer->drawRect(Box2d(Vector2d(32.0, 32.0), Vector2d(56.0, 56.0)), svg::StrokeParams{});
  oracleRenderer->popIsolatedLayer();
  oracleRenderer->setPaint(bluePaint);
  const Path ringPath = PathBuilder()
                            .addRect(Box2d(Vector2d(6.0, 6.0), Vector2d(38.0, 38.0)))
                            .addRect(Box2d(Vector2d(15.0, 15.0), Vector2d(29.0, 29.0)))
                            .build();
  svg::PathShape ringShape{.path = &ringPath, .fillRule = FillRule::EvenOdd};
  oracleRenderer->drawPath(ringShape, svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap expected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());

  editor::tests::CompareBitmapToBitmap(actual, expected, "lottie_scope_zorder_and_hole",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(LottieTest, ClampsRectRoundnessAndClipsToCompositionBounds) {
  constexpr std::string_view kCapsule = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,16]},"s":{"a":0,"k":[48,16]},"r":{"a":0,"k":40}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  const Box2d capsuleTarget = Box2d::WithSize(Vector2d(64.0, 32.0));
  const svg::RenderViewport capsuleViewport{.size = Vector2d(64.0, 32.0), .devicePixelRatio = 1.0};
  std::unique_ptr<svg::RendererInterface> lottieRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(lottieRenderer, NotNull());
  static_cast<void>(lottieRenderer->consumeReadbackStats());
  lottieRenderer->beginFrame(capsuleViewport);
  EXPECT_TRUE(Player(RequireAnimation(kCapsule)).render(*lottieRenderer, capsuleTarget));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap capsuleActual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  std::unique_ptr<svg::RendererInterface> oracleRenderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(oracleRenderer, NotNull());
  oracleRenderer->beginFrame(capsuleViewport);
  svg::PaintParams redPaint;
  redPaint.viewBox = capsuleTarget;
  redPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
  oracleRenderer->setPaint(redPaint);
  const Path capsulePath =
      PathBuilder()
          .addRoundedRect(Box2d(Vector2d(8.0, 8.0), Vector2d(56.0, 24.0)), 8.0, 8.0)
          .build();
  svg::PathShape capsuleShape{.path = &capsulePath};
  oracleRenderer->drawPath(capsuleShape, svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap capsuleExpected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());
  editor::tests::CompareBitmapToBitmap(capsuleActual, capsuleExpected, "lottie_rect_shared_radius",
                                       editor::tests::PixelmatchIdentityParams());

  constexpr std::string_view kOffComp = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[-8,16]},"s":{"a":0,"k":[32,32]}},
        {"ty":"fl","c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  lottieRenderer->beginFrame(capsuleViewport);
  EXPECT_TRUE(Player(RequireAnimation(kOffComp)).render(*lottieRenderer, capsuleTarget));
  lottieRenderer->endFrame();
  EXPECT_EQ(lottieRenderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap clippedActual = svg::SnapshotActiveFrame(*lottieRenderer);
  static_cast<void>(lottieRenderer->consumeReadbackStats());

  oracleRenderer->beginFrame(capsuleViewport);
  svg::PaintParams bluePaint;
  bluePaint.viewBox = capsuleTarget;
  bluePaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 255, 255)));
  oracleRenderer->setPaint(bluePaint);
  oracleRenderer->drawRect(Box2d(Vector2d(16.0, 0.0), Vector2d(24.0, 32.0)), svg::StrokeParams{});
  oracleRenderer->endFrame();
  const svg::RendererBitmap clippedExpected = svg::SnapshotActiveFrame(*oracleRenderer);
  static_cast<void>(oracleRenderer->consumeReadbackStats());
  editor::tests::CompareBitmapToBitmap(clippedActual, clippedExpected, "lottie_letterbox_comp_clip",
                                       editor::tests::PixelmatchIdentityParams());
}

}  // namespace
}  // namespace donner::lottie
