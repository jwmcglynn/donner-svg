#include "donner/lottie/LottieAnimation.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/encoding/Base64.h"
#include "donner/css/Color.h"
#include "donner/lottie/LottieEvaluator.h"
#include "donner/lottie/LottiePathOps.h"
#include "donner/lottie/LottiePlayer.h"
#include "donner/svg/core/PreserveAspectRatio.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"

namespace donner::lottie {
namespace {

using ::testing::NotNull;

Animation RequireAnimation(std::string_view json, const LottieLimits& limits = {}) {
  const auto* data = reinterpret_cast<const std::uint8_t*>(json.data());
  auto result = Animation::FromJson(std::span<const std::uint8_t>(data, json.size()), limits);
  EXPECT_TRUE(std::holds_alternative<Animation>(result));
  if (const auto* err = std::get_if<LottieError>(&result)) {
    ADD_FAILURE() << "Unexpected LottieError: " << err->message;
    constexpr std::string_view kFallback = R"({"v":"5.7.0","fr":30,"ip":0,"op":1,"w":1,"h":1})";
    const auto* fb = reinterpret_cast<const std::uint8_t*>(kFallback.data());
    return std::get<Animation>(
        Animation::FromJson(std::span<const std::uint8_t>(fb, kFallback.size())));
  }
  return std::get<Animation>(std::move(result));
}

svg::RendererBitmap RenderFrameWithZeroReadbacks(const Player& player, int width, int height) {
  const Box2d target = Box2d::WithSize(Vector2d(width, height));
  const svg::RenderViewport viewport{.size = Vector2d(width, height), .devicePixelRatio = 1.0};
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  EXPECT_THAT(renderer, NotNull());
  if (!renderer) {
    return {};
  }
  static_cast<void>(renderer->consumeReadbackStats());
  renderer->beginFrame(viewport);
  EXPECT_TRUE(player.render(*renderer, target, svg::PreserveAspectRatio::Default()));
  renderer->endFrame();
  EXPECT_EQ(renderer->consumeReadbackStats().count, 0);
  const svg::RendererBitmap bitmap = svg::SnapshotActiveFrame(*renderer);
  static_cast<void>(renderer->consumeReadbackStats());
  return bitmap;
}

std::array<std::uint8_t, 4> PixelAt(const svg::RendererBitmap& bitmap, int x, int y) {
  const std::size_t idx =
      (static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap.dimensions.x) +
       static_cast<std::size_t>(x)) *
      4u;
  if (idx + 3u >= bitmap.pixels.size()) {
    return {0, 0, 0, 0};
  }
  return {bitmap.pixels[idx], bitmap.pixels[idx + 1u], bitmap.pixels[idx + 2u],
          bitmap.pixels[idx + 3u]};
}

void AppendBe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<std::uint8_t>& out, const char type[4],
                    std::span<const std::uint8_t> data) {
  AppendBe32(out, static_cast<std::uint32_t>(data.size()));
  const std::size_t crcStart = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  const uLong crc =
      crc32(crc32(0L, Z_NULL, 0), out.data() + crcStart, static_cast<uInt>(out.size() - crcStart));
  AppendBe32(out, static_cast<std::uint32_t>(crc));
}

std::string MakeSolidPngDataUri(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
  std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::uint8_t> ihdr;
  AppendBe32(ihdr, 2u);
  AppendBe32(ihdr, 2u);
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
  AppendPngChunk(png, "IHDR", ihdr);

  std::vector<std::uint8_t> raw;
  for (int y = 0; y < 2; ++y) {
    raw.push_back(0);
    for (int x = 0; x < 2; ++x) {
      raw.insert(raw.end(), {r, g, b, a});
    }
  }
  uLongf compressedLen = compressBound(static_cast<uLong>(raw.size()));
  std::vector<std::uint8_t> idat(compressedLen);
  EXPECT_EQ(compress2(idat.data(), &compressedLen, raw.data(), static_cast<uLong>(raw.size()),
                      Z_DEFAULT_COMPRESSION),
            Z_OK);
  idat.resize(compressedLen);
  AppendPngChunk(png, "IDAT", idat);
  AppendPngChunk(png, "IEND", {});
  return "data:image/png;base64," + EncodeBase64Data(png);
}

TEST(LottieEvaluatorTest, EvaluatesLinearHoldEaseSpatialAndSplitProperties) {
  Property<double> scalar;
  scalar.animated = true;
  scalar.keyframes = {
      {.timeFrame = 0.0,
       .startValue = 0.0,
       .hold = false,
       .easeOut = {0.0, 0.0},
       .easeIn = {1.0, 1.0}},
      {.timeFrame = 10.0, .startValue = 100.0, .hold = true},
      {.timeFrame = 20.0, .startValue = 200.0},
  };
  EXPECT_NEAR(EvaluateScalar(scalar, 5.0), 50.0, 1e-3);
  EXPECT_NEAR(EvaluateScalar(scalar, 15.0), 100.0, 1e-3);
  EXPECT_NEAR(EvaluateScalar(scalar, 25.0), 200.0, 1e-3);

  const double eased = SolveCubicBezierEase(0.5, {0.42, 0.0}, {0.58, 1.0});
  EXPECT_NEAR(eased, 0.5, 1e-2);
  EXPECT_GT(SolveCubicBezierEase(0.25, {0.0, 0.8}, {0.2, 1.0}), 0.4);

  Property<Vector2d> spatial;
  spatial.animated = true;
  spatial.keyframes = {
      {
          .timeFrame = 0.0,
          .startValue = Vector2d(0.0, 0.0),
          .easeOut = {0.0, 0.0},
          .easeIn = {1.0, 1.0},
          .spatialOut = Vector2d(0.0, 40.0),
          .spatialIn = Vector2d(0.0, 40.0),
      },
      {.timeFrame = 10.0, .startValue = Vector2d(40.0, 0.0)},
  };
  const Vector2d mid = EvaluateVector2(spatial, 5.0);
  EXPECT_NEAR(mid.x, 20.0, 2.0);
  EXPECT_GT(mid.y, 20.0);

  TransformProps split;
  split.splitPosition = true;
  split.positionX.staticValue = 12.0;
  split.positionY.staticValue = 34.0;
  const Transform2d xform = EvaluateTransform(split, 0.0);
  EXPECT_NEAR(xform.data[4], 12.0, 1e-6);
  EXPECT_NEAR(xform.data[5], 34.0, 1e-6);
}

TEST(LottiePathOpsTest, TrimsPathsSimultaneouslyIndividuallyAndWithWrapOffset) {
  const Path line = PathBuilder().moveTo({0.0, 0.0}).lineTo({100.0, 0.0}).build();
  const Path half = TrimPath(line, 25.0, 75.0, 0.0, 1024u);
  ASSERT_FALSE(half.empty());
  EXPECT_NEAR(half.bounds().topLeft.x, 25.0, 1e-2);
  EXPECT_NEAR(half.bounds().bottomRight.x, 75.0, 1e-2);

  const Path swapped = TrimPath(line, 75.0, 25.0, 0.0, 1024u);
  EXPECT_NEAR(swapped.bounds().topLeft.x, 25.0, 1e-2);
  EXPECT_NEAR(swapped.bounds().bottomRight.x, 75.0, 1e-2);

  const Path wrapped = TrimPath(line, 0.0, 40.0, 288.0, 1024u);
  ASSERT_FALSE(wrapped.empty());
  EXPECT_NEAR(wrapped.bounds().topLeft.x, 0.0, 1e-2);
  EXPECT_NEAR(wrapped.bounds().bottomRight.x, 100.0, 1e-2);

  const Path line2 = PathBuilder().moveTo({0.0, 10.0}).lineTo({100.0, 10.0}).build();
  const std::array<Path, 2> both = {line, line2};
  const std::vector<Path> individual = TrimPaths(both, 0.0, 50.0, 0.0, true, 1024u);
  EXPECT_EQ(individual.size(), 2u);
  const std::vector<Path> simultaneous = TrimPaths(both, 0.0, 50.0, 0.0, false, 1024u);
  EXPECT_EQ(simultaneous.size(), 1u);
  EXPECT_NEAR(simultaneous.front().bounds().topLeft.y, 0.0, 1e-2);
  EXPECT_NEAR(simultaneous.front().bounds().bottomRight.y, 0.0, 1e-2);
}

TEST(LottieAnimationTest, RendersLinearAndRadialGradientsWithZeroReadbacks) {
  constexpr std::string_view kLinear = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[64,64]}},
        {"ty":"gf","t":1,"o":{"a":0,"k":100},"s":{"a":0,"k":[0,32]},"e":{"a":0,"k":[64,32]},
         "g":{"p":2,"k":{"a":0,"k":[0,1,0,0,1,0,0,1]}}}
      ]
    }]
  })";
  const svg::RendererBitmap linearBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kLinear)), 64, 64);
  const auto left = PixelAt(linearBmp, 2, 32);
  const auto right = PixelAt(linearBmp, 61, 32);
  EXPECT_GT(left[0], 200);
  EXPECT_LT(left[2], 60);
  EXPECT_GT(right[2], 200);
  EXPECT_LT(right[0], 60);

  constexpr std::string_view kRadial = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[64,64]}},
        {"ty":"gf","t":2,"o":{"a":0,"k":100},"s":{"a":0,"k":[32,32]},"e":{"a":0,"k":[64,32]},
         "h":{"a":0,"k":0},"a":{"a":0,"k":0},
         "g":{"p":2,"k":{"a":0,"k":[0,0,1,0,1,0,0,1]}}}
      ]
    }]
  })";
  const svg::RendererBitmap radialBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kRadial)), 64, 64);
  const auto center = PixelAt(radialBmp, 32, 32);
  const auto corner = PixelAt(radialBmp, 2, 2);
  EXPECT_GT(center[1], 200);
  EXPECT_GT(corner[2], 200);
}

TEST(LottieAnimationTest, RendersMasksSubtractAndTrackMattesWithZeroReadbacks) {
  constexpr std::string_view kMasked = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":1,"sw":64,"sh":64,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[8,8],[56,8],[56,56],[8,56]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"s","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[24,24],[40,24],[40,40],[24,40]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  const svg::RendererBitmap maskedBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kMasked)), 64, 64);
  EXPECT_EQ(PixelAt(maskedBmp, 2, 2)[3], 0);
  EXPECT_GT(PixelAt(maskedBmp, 16, 16)[0], 220);
  EXPECT_EQ(PixelAt(maskedBmp, 32, 32)[3], 0);

  constexpr std::string_view kAlphaInverted = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":64,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#00ff00","tt":2,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  const svg::RendererBitmap matteBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kAlphaInverted)), 64, 64);
  EXPECT_EQ(PixelAt(matteBmp, 10, 32)[3], 0);
  EXPECT_GT(PixelAt(matteBmp, 50, 32)[1], 220);
}

TEST(LottieAnimationTest, RendersPrecompRepeaterBlendModeAndDepthLimit) {
  constexpr std::string_view kPrecompAndRepeater = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "assets":[{
      "id":"comp_0","w":32,"h":32,
      "layers":[{
        "ind":1,"ty":4,"ip":0,"op":30,"st":0,
        "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
        "shapes":[
          {"ty":"rc","p":{"a":0,"k":[8,8]},"s":{"a":0,"k":[12,12]}},
          {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}},
          {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
           "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[16,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}}
        ]
      }]
    }],
    "layers":[
      {"ind":1,"ty":0,"refId":"comp_0","w":32,"h":32,"bm":1,"ip":0,"op":30,"st":0,"sr":1,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#00ffff","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  const svg::RendererBitmap bmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kPrecompAndRepeater)), 64, 64);
  const auto copy0 = PixelAt(bmp, 8, 8);
  const auto copy1 = PixelAt(bmp, 24, 8);
  const auto bg = PixelAt(bmp, 50, 50);
  EXPECT_LT(copy0[0], 20);
  EXPECT_LT(copy0[1], 20);
  EXPECT_LT(copy1[0], 20);
  EXPECT_GT(bg[1], 220);
  EXPECT_GT(bg[2], 220);

  constexpr std::string_view kRecursivePrecomp = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "assets":[{"id":"loop","w":32,"h":32,"layers":[
      {"ind":1,"ty":0,"refId":"loop","w":32,"h":32,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]}],
    "layers":[{"ind":1,"ty":0,"refId":"loop","w":32,"h":32,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}]
  })";
  LottieLimits limits;
  limits.maxPrecompDepth = 4u;
  Player recPlayer(RequireAnimation(kRecursivePrecomp, limits));
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(renderer, NotNull());
  static_cast<void>(renderer->consumeReadbackStats());
  renderer->beginFrame({.size = Vector2d(32.0, 32.0), .devicePixelRatio = 1.0});
  EXPECT_FALSE(recPlayer.render(*renderer, Box2d::WithSize(Vector2d(32.0, 32.0))));
  renderer->endFrame();
  EXPECT_EQ(renderer->consumeReadbackStats().count, 0);
}

TEST(LottieAnimationTest, RendersEmbeddedPngImageAssetWithZeroReadbacks) {
  const std::string dataUri = MakeSolidPngDataUri(255, 128, 0, 255);
  const std::string json =
      R"({"v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,"assets":[{"id":"img_0","w":16,"h":16,"e":1,"p":")" +
      dataUri +
      R"("}],"layers":[{"ind":1,"ty":2,"refId":"img_0","ip":0,"op":30,"st":0,"ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[8,8]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}]})";
  const svg::RendererBitmap bmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(json)), 32, 32);
  const auto inside = PixelAt(bmp, 16, 16);
  const auto outside = PixelAt(bmp, 2, 2);
  EXPECT_GT(inside[0], 220);
  EXPECT_GT(inside[1], 100);
  EXPECT_LT(inside[2], 30);
  EXPECT_EQ(outside[3], 0);
}

TEST(LottieAnimationTest, SortsUnsortedKeyframesHandlesHugeLerpAndInvertedMask) {
  constexpr std::string_view kUnsorted = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":1,"k":[{"t":20,"s":[50,32]},{"t":0,"s":[10,32]}]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[12,12]}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  Player unsortedPlayer(RequireAnimation(kUnsorted));
  unsortedPlayer.setFrame(10.0);
  const svg::RendererBitmap bmp = RenderFrameWithZeroReadbacks(unsortedPlayer, 64, 64);
  EXPECT_GT(PixelAt(bmp, 30, 32)[0], 220);
  EXPECT_EQ(PixelAt(bmp, 10, 32)[3], 0);

  Property<double> extreme;
  extreme.animated = true;
  extreme.keyframes = {
      {.timeFrame = 0.0, .startValue = 1e308},
      {.timeFrame = 10.0, .startValue = -1e308},
  };
  EXPECT_TRUE(std::isfinite(EvaluateScalar(extreme, 0.0)));
  EXPECT_TRUE(std::isfinite(EvaluateScalar(extreme, 5.0)));

  constexpr std::string_view kInvertedMask = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":1,"sw":64,"sh":64,"sc":"#0000ff","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":true,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[20,20],[44,20],[44,44],[20,44]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  const svg::RendererBitmap invBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kInvertedMask)), 64, 64);
  EXPECT_GT(PixelAt(invBmp, 4, 4)[2], 220);
  EXPECT_EQ(PixelAt(invBmp, 32, 32)[3], 0);
}

TEST(LottieAnimationTest, RendersLumaAndLumaInvertedMattesAndGradientStrokeWithZeroReadbacks) {
  constexpr std::string_view kLumaMatte = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":64,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#ff0000","tt":3,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  const svg::RendererBitmap lumaBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kLumaMatte)), 64, 64);
  EXPECT_GT(PixelAt(lumaBmp, 10, 32)[0], 220);
  EXPECT_EQ(PixelAt(lumaBmp, 50, 32)[3], 0);

  constexpr std::string_view kLumaInverted = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":64,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#0000ff","tt":4,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  const svg::RendererBitmap lumaInvBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kLumaInverted)), 64, 64);
  EXPECT_EQ(PixelAt(lumaInvBmp, 10, 32)[3], 0);
  EXPECT_GT(PixelAt(lumaInvBmp, 50, 32)[2], 220);

  constexpr std::string_view kGradientStroke = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[48,48]}},
        {"ty":"gs","t":1,"o":{"a":0,"k":100},"w":{"a":0,"k":10},"s":{"a":0,"k":[8,32]},"e":{"a":0,"k":[56,32]},
         "g":{"p":2,"k":{"a":0,"k":[0,1,0,0,1,0,0,1]}}}
      ]
    }]
  })";
  const svg::RendererBitmap gsBmp =
      RenderFrameWithZeroReadbacks(Player(RequireAnimation(kGradientStroke)), 64, 64);
  EXPECT_GT(PixelAt(gsBmp, 8, 32)[0], 200);
  EXPECT_GT(PixelAt(gsBmp, 56, 32)[2], 200);
}

}  // namespace
}  // namespace donner::lottie
