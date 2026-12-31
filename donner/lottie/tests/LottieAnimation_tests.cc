#include "donner/lottie/LottieAnimation.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/encoding/Base64.h"
#include "donner/css/Color.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/lottie/LottieEvaluator.h"
#include "donner/lottie/LottiePathOps.h"
#include "donner/lottie/LottiePlayer.h"
#include "donner/svg/core/Gradient.h"
#include "donner/svg/core/PreserveAspectRatio.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"

namespace donner::lottie {
namespace {

using ::testing::Field;
using ::testing::NotNull;
using ::testing::VariantWith;

Animation RequireAnimation(std::string_view json, const LottieLimits& limits = {}) {
  const auto* data = reinterpret_cast<const std::uint8_t*>(json.data());
  auto result = Animation::FromJson(std::span<const std::uint8_t>(data, json.size()), limits);
  EXPECT_THAT(result, VariantWith<Animation>(::testing::_));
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

template <typename DrawFn>
svg::RendererBitmap RenderOracle(int width, int height, DrawFn&& drawFn) {
  const svg::RenderViewport viewport{.size = Vector2d(width, height), .devicePixelRatio = 1.0};
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  EXPECT_THAT(renderer, NotNull());
  if (!renderer) {
    return {};
  }
  static_cast<void>(renderer->consumeReadbackStats());
  renderer->beginFrame(viewport);
  drawFn(*renderer, Box2d::WithSize(Vector2d(width, height)));
  renderer->endFrame();
  const svg::RendererBitmap bitmap = svg::SnapshotActiveFrame(*renderer);
  static_cast<void>(renderer->consumeReadbackStats());
  return bitmap;
}

void ExpectMatchesOracle(const Player& player, int width, int height, std::string_view label,
                         const std::function<void(svg::RendererInterface&, const Box2d&)>& draw) {
  const svg::RendererBitmap actual = RenderFrameWithZeroReadbacks(player, width, height);
  const svg::RendererBitmap expected = RenderOracle(width, height, draw);
  editor::tests::CompareBitmapToBitmap(actual, expected, label,
                                       editor::tests::PixelmatchIdentityParams());
}

svg::PaintParams SolidFillPaint(const Box2d& viewBox, css::RGBA rgba) {
  svg::PaintParams paint;
  paint.viewBox = viewBox;
  paint.fill = svg::PaintServer::Solid(css::Color(rgba));
  paint.stroke = svg::PaintServer::None{};
  return paint;
}

std::shared_ptr<const svg::InlineGradient> MakeTwoStopLinear(Vector2d start, Vector2d end,
                                                             css::RGBA c0, css::RGBA c1) {
  auto grad = std::make_shared<svg::InlineGradient>();
  grad->type = svg::InlineGradient::Type::Linear;
  grad->start = start;
  grad->end = end;
  grad->stops = {
      {.offset = 0.0f, .color = css::Color(c0), .opacity = 1.0f},
      {.offset = 1.0f, .color = css::Color(c1), .opacity = 1.0f},
  };
  return grad;
}

std::shared_ptr<const svg::InlineGradient> MakeTwoStopRadial(Vector2d center, double radius,
                                                             css::RGBA c0, css::RGBA c1) {
  auto grad = std::make_shared<svg::InlineGradient>();
  grad->type = svg::InlineGradient::Type::Radial;
  grad->start = center;
  grad->focal = center;
  grad->radius = radius;
  grad->focalRadius = 0.0;
  grad->stops = {
      {.offset = 0.0f, .color = css::Color(c0), .opacity = 1.0f},
      {.offset = 1.0f, .color = css::Color(c1), .opacity = 1.0f},
  };
  return grad;
}

Path BuildQuadMaskPath(Vector2d topLeft, Vector2d bottomRight) {
  return PathBuilder().addRect(Box2d(topLeft, bottomRight)).build();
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
  const Transform2d parentFromLocal = EvaluateTransform(split, 0.0);
  EXPECT_NEAR(parentFromLocal.data[4], 12.0, 1e-6);
  EXPECT_NEAR(parentFromLocal.data[5], 34.0, 1e-6);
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
  const std::array<std::size_t, 2> indices = {0u, 1u};
  const std::vector<IndexedTrimmedPath> simultaneous =
      TrimIndexedPaths(both, indices, 0.0, 50.0, 0.0, false, 1024u);
  EXPECT_EQ(simultaneous.size(), 2u);
  const std::vector<IndexedTrimmedPath> individual =
      TrimIndexedPaths(both, indices, 0.0, 50.0, 0.0, true, 1024u);
  ASSERT_EQ(individual.size(), 1u);
  EXPECT_EQ(individual.front().itemIndex, 0u);
  EXPECT_NEAR(individual.front().path.bounds().topLeft.y, 0.0, 1e-2);
  EXPECT_NEAR(individual.front().path.bounds().bottomRight.y, 0.0, 1e-2);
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
  ExpectMatchesOracle(Player(RequireAnimation(kLinear)), 64, 64, "lottie_anim_linear_gradient",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = MakeTwoStopLinear({0, 32}, {64, 32}, css::RGBA(255, 0, 0, 255),
                                                       css::RGBA(0, 0, 255, 255));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(box, svg::StrokeParams{});
                      });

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
  ExpectMatchesOracle(Player(RequireAnimation(kRadial)), 64, 64, "lottie_anim_radial_gradient",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = MakeTwoStopRadial({32, 32}, 32.0, css::RGBA(0, 255, 0, 255),
                                                       css::RGBA(0, 0, 255, 255));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kZeroRadiusRadial = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[16,16]},"s":{"a":0,"k":[32,32]}},
        {"ty":"gf","t":2,"o":{"a":0,"k":100},"s":{"a":0,"k":[16,16]},"e":{"a":0,"k":[16,16]},
         "h":{"a":0,"k":0},"a":{"a":0,"k":0},
         "g":{"p":2,"k":{"a":0,"k":[0,1,0,0,1,0,0,1]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kZeroRadiusRadial)), 32, 32,
                      "lottie_anim_zero_radius_radial",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 255, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kOpacityBreakpoint = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,16]},"s":{"a":0,"k":[64,32]}},
        {"ty":"gf","t":1,"o":{"a":0,"k":100},"s":{"a":0,"k":[0,16]},"e":{"a":0,"k":[64,16]},
         "g":{"p":3,"k":{"a":0,"k":[0,1,1,1,0.75,1,1,1,1,1,1,1,0,1,0.5,0,1,1]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kOpacityBreakpoint)), 64, 32, "lottie_anim_gradient_opacity_midpoint",
      [](svg::RendererInterface& r, const Box2d& box) {
        auto grad = std::make_shared<svg::InlineGradient>();
        grad->type = svg::InlineGradient::Type::Linear;
        grad->start = {0, 16};
        grad->end = {64, 16};
        grad->stops = {
            {.offset = 0.0f, .color = css::Color(css::RGBA(255, 255, 255, 255)), .opacity = 1.0f},
            {.offset = 0.5f, .color = css::Color(css::RGBA(255, 255, 255, 255)), .opacity = 0.0f},
            {.offset = 0.75f, .color = css::Color(css::RGBA(255, 255, 255, 255)), .opacity = 0.5f},
            {.offset = 1.0f, .color = css::Color(css::RGBA(255, 255, 255, 255)), .opacity = 1.0f},
        };
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = grad;
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(box, svg::StrokeParams{});
      });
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
  ExpectMatchesOracle(Player(RequireAnimation(kMasked)), 64, 64, "lottie_anim_mask_add_subtract",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        const Path ring = PathBuilder()
                                              .addRect(Box2d({8, 8}, {56, 56}))
                                              .addRect(Box2d({24, 24}, {40, 40}))
                                              .build();
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        svg::PathShape shape{.path = &ring, .fillRule = FillRule::EvenOdd};
                        r.drawPath(shape, svg::StrokeParams{});
                      });

  constexpr std::string_view kMaskOrder = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":1,"sw":64,"sh":64,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[8,8],[56,8],[56,56],[8,56]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"s","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[8,8],[56,8],[56,56],[8,56]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[8,8],[56,8],[56,56],[8,56]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kMaskOrder)), 64, 64, "lottie_anim_mask_order_a_s_a",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({8, 8}, {56, 56}), svg::StrokeParams{});
                      });

  constexpr std::string_view kAlphaInverted = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":64,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#00ff00","tt":2,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAlphaInverted)), 64, 64,
                      "lottie_anim_alpha_inverted_matte",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 255, 0, 255)));
                        r.drawRect(Box2d({32, 0}, {64, 64}), svg::StrokeParams{});
                      });

  constexpr std::string_view kOutOfRangeMatte = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"ty":1,"sw":64,"sh":64,"sc":"#ffffff","td":1,"ip":10,"op":20,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#00ff00","tt":1,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kOutOfRangeMatte)), 64, 64,
                      "lottie_anim_matte_out_of_range",
                      [](svg::RendererInterface&, const Box2d&) {});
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
  ExpectMatchesOracle(Player(RequireAnimation(kPrecompAndRepeater)), 64, 64,
                      "lottie_anim_precomp_repeater_multiply",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 255, 255, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                        r.pushIsolatedLayer(1.0, svg::MixBlendMode::Multiply);
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({2, 2}, {14, 14}), svg::StrokeParams{});
                        r.drawRect(Box2d({18, 2}, {30, 14}), svg::StrokeParams{});
                        r.popIsolatedLayer();
                      });

  constexpr std::string_view kRepeaterBeforeFill = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[12,16]},"s":{"a":0,"k":[12,12]}},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[24,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"fl","c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kRepeaterBeforeFill)), 64, 32,
                      "lottie_anim_repeater_before_fill",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 255, 255)));
                        r.drawRect(Box2d({6, 10}, {18, 22}), svg::StrokeParams{});
                        r.drawRect(Box2d({30, 10}, {42, 22}), svg::StrokeParams{});
                      });

  constexpr std::string_view kTrimAfterFill = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[16,16]},"s":{"a":0,"k":[16,16]}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}},
        {"ty":"rc","p":{"a":0,"k":[48,16]},"s":{"a":0,"k":[16,16]}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":100},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kTrimAfterFill)), 64, 32,
                      "lottie_anim_trim_preserves_prior_fill",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({8, 8}, {24, 24}), svg::StrokeParams{});
                      });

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
  ExpectMatchesOracle(Player(RequireAnimation(json)), 32, 32, "lottie_anim_embedded_png",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 128, 0, 255)));
                        r.drawRect(Box2d({8, 8}, {24, 24}), svg::StrokeParams{});
                      });
}

TEST(LottieAnimationTest, SortsUnsortedKeyframesHandlesValuelessTerminalAndInvertedMask) {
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
  ExpectMatchesOracle(unsortedPlayer, 64, 64, "lottie_anim_unsorted_keyframes",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({24, 26}, {36, 38}), svg::StrokeParams{});
                      });

  constexpr std::string_view kValuelessTerminal = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":1,"k":[{"t":0,"s":[10,16],"e":[40,16]},{"t":10}]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[12,12]}},
        {"ty":"fl","c":{"a":0,"k":[0,1,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  Player terminalPlayer(RequireAnimation(kValuelessTerminal));
  terminalPlayer.setFrame(10.0);
  ExpectMatchesOracle(terminalPlayer, 64, 32, "lottie_anim_valueless_terminal_kf",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 255, 0, 255)));
                        r.drawRect(Box2d({34, 10}, {46, 22}), svg::StrokeParams{});
                      });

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
  ExpectMatchesOracle(Player(RequireAnimation(kInvertedMask)), 64, 64, "lottie_anim_inverted_mask",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        const Path hole = BuildQuadMaskPath({0, 0}, {64, 64});
                        const Path cut =
                            PathBuilder().addPath(hole).addRect(Box2d({20, 20}, {44, 44})).build();
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 255, 255)));
                        svg::PathShape shape{.path = &cut, .fillRule = FillRule::EvenOdd};
                        r.drawPath(shape, svg::StrokeParams{});
                      });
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
  ExpectMatchesOracle(Player(RequireAnimation(kLumaMatte)), 64, 64, "lottie_anim_luma_matte",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({0, 0}, {32, 64}), svg::StrokeParams{});
                      });

  constexpr std::string_view kLumaInverted = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":64,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":64,"sh":64,"sc":"#0000ff","tt":4,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kLumaInverted)), 64, 64,
                      "lottie_anim_luma_inverted_matte",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 255, 255)));
                        r.drawRect(Box2d({32, 0}, {64, 64}), svg::StrokeParams{});
                      });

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
  ExpectMatchesOracle(
      Player(RequireAnimation(kGradientStroke)), 64, 64, "lottie_anim_gradient_stroke",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 10.0;
        stroke.lineCap = svg::StrokeLinecap::Round;
        stroke.lineJoin = svg::StrokeLinejoin::Round;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = MakeTwoStopLinear({8, 32}, {56, 32}, css::RGBA(255, 0, 0, 255),
                                         css::RGBA(0, 0, 255, 255));
        paint.strokeParams = stroke;
        paint.drawFillComponent = false;
        paint.drawStrokeComponent = true;
        r.setPaint(paint);
        const Path rect = PathBuilder().addRect(Box2d({8, 8}, {56, 56})).build();
        svg::PathShape shape{.path = &rect};
        r.drawPath(shape, stroke);
      });
}

TEST(LottieAnimationTest, HandlesTrimBeforeStrokeSubgroupModifiersEmptyIntersectAndHardStops) {
  constexpr std::string_view kStrokeThenTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,16],[50,16]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":6},"lc":1,"lj":1},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kStrokeThenTrim)), 64, 32, "lottie_anim_stroke_then_trim",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 6.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        paint.strokeParams = stroke;
        paint.drawFillComponent = false;
        paint.drawStrokeComponent = true;
        r.setPaint(paint);
        const Path line = PathBuilder().moveTo({10, 16}).lineTo({30, 16}).build();
        svg::PathShape shape{.path = &line};
        r.drawPath(shape, stroke);
      });

  constexpr std::string_view kSubgroupRepeaterOuterFill = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"rc","p":{"a":0,"k":[12,16]},"s":{"a":0,"k":[12,12]}},
          {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
           "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[24,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"fl","c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kSubgroupRepeaterOuterFill)), 64, 32,
                      "lottie_anim_subgroup_repeater_outer_fill",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 255, 255)));
                        r.drawRect(Box2d({6, 10}, {18, 22}), svg::StrokeParams{});
                        r.drawRect(Box2d({30, 10}, {42, 22}), svg::StrokeParams{});
                      });

  constexpr std::string_view kEmptyIntersectMask = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"i","inv":false,"o":{"a":0,"k":0},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kEmptyIntersectMask)), 32, 32,
                      "lottie_anim_empty_intersect_mask",
                      [](svg::RendererInterface&, const Box2d&) {});

  constexpr std::string_view kHardStopGradient = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,16]},"s":{"a":0,"k":[64,32]}},
        {"ty":"gf","t":1,"o":{"a":0,"k":100},"s":{"a":0,"k":[0,16]},"e":{"a":0,"k":[64,16]},
         "g":{"p":4,"k":{"a":0,"k":[0,1,0,0,0.5,1,0,0,0.5,0,0,1,1,0,0,1]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kHardStopGradient)), 64, 32, "lottie_anim_hard_stop_gradient",
      [](svg::RendererInterface& r, const Box2d& box) {
        auto gradient = std::make_shared<svg::InlineGradient>();
        gradient->start = Vector2d(0, 16);
        gradient->end = Vector2d(64, 16);
        gradient->stops = {
            {.offset = 0.0f, .color = css::Color(css::RGBA(255, 0, 0, 255)), .opacity = 1.0f},
            {.offset = 0.5f, .color = css::Color(css::RGBA(255, 0, 0, 255)), .opacity = 1.0f},
            {.offset = 0.5f, .color = css::Color(css::RGBA(0, 0, 255, 255)), .opacity = 1.0f},
            {.offset = 1.0f, .color = css::Color(css::RGBA(0, 0, 255, 255)), .opacity = 1.0f},
        };
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = gradient;
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(box, svg::StrokeParams{});
      });

  constexpr std::string_view kTimeRemapEndpoint = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "assets":[{"id":"pre","w":32,"h":32,"layers":[
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#00ff00","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]}],
    "layers":[{"ind":1,"ty":0,"refId":"pre","w":32,"h":32,"ip":0,"op":30,"st":0,
      "tm":{"a":0,"k":1.0},
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kTimeRemapEndpoint)), 32, 32,
                      "lottie_anim_timeremap_outpoint",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 255, 0, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kSplitVectorEase = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":120,"h":120,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},
            "p":{"a":1,"k":[{"t":0,"s":[0,0],"o":{"x":[0,0.3333333333333333],"y":[0,0]},"i":{"x":[1,0.6666666666666667],"y":[1,0]}},{"t":10,"s":[100,100]}]},
            "s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[10,10]}},
        {"ty":"fl","c":{"a":0,"k":[1,0,1,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  Player splitEasePlayer(RequireAnimation(kSplitVectorEase));
  splitEasePlayer.setFrame(5.0);
  ExpectMatchesOracle(splitEasePlayer, 120, 120, "lottie_anim_split_vector_ease",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 255, 255)));
                        r.drawRect(Box2d({45, 7.5}, {55, 17.5}), svg::StrokeParams{});
                      });
}

TEST(LottieAnimationTest, HandlesRound3TrimRepeaterInvertedMaskPrecompAndBlendOrder) {
  constexpr std::string_view kTrimModeSimultaneous = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,10],[50,10]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,22],[50,22]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kTrimModeSimultaneous)), 64, 32,
                      "lottie_anim_r3_trim_m1", [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path l1 = PathBuilder().moveTo({10, 10}).lineTo({30, 10}).build();
                        const Path l2 = PathBuilder().moveTo({10, 22}).lineTo({30, 22}).build();
                        r.drawPath(svg::PathShape{.path = &l1}, stroke);
                        r.drawPath(svg::PathShape{.path = &l2}, stroke);
                      });

  constexpr std::string_view kTrimModeIndividually = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,10],[50,10]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,22],[50,22]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kTrimModeIndividually)), 64, 32,
                      "lottie_anim_r3_trim_m2", [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path l1 = PathBuilder().moveTo({10, 10}).lineTo({50, 10}).build();
                        r.drawPath(svg::PathShape{.path = &l1}, stroke);
                      });

  constexpr std::string_view kRepeaterAnchorAndOffset = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[10,16]},"s":{"a":0,"k":[8,8]}},
        {"ty":"fl","c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100}},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0.5},"m":1,
         "tr":{"a":{"a":0,"k":[10,0]},"p":{"a":0,"k":[20,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kRepeaterAnchorAndOffset)), 64, 32,
                      "lottie_anim_r3_repeater_anchor_frac_offset",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 255, 255)));
                        r.drawRect(Box2d({16, 12}, {24, 20}), svg::StrokeParams{});
                        r.drawRect(Box2d({36, 12}, {44, 20}), svg::StrokeParams{});
                      });

  constexpr std::string_view kInvertedAddOpacityMask = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":true,"o":{"a":0,"k":50},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[16,0],[16,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kInvertedAddOpacityMask)), 32, 32,
                      "lottie_anim_r3_inverted_add_opacity",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.pushMask(box, svg::MaskType::Alpha);
                        r.pushMaskCompositeLayer(svg::MaskComposite::Add);
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 255, 255, 255)));
                        r.drawRect(Box2d({0, 0}, {16, 32}), svg::StrokeParams{});
                        r.popMaskCompositeLayer();
                        r.pushMaskCompositeLayer(svg::MaskComposite::Subtract);
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 255, 255, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                        r.popMaskCompositeLayer();
                        r.pushMaskCompositeLayer(svg::MaskComposite::Intersect);
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 255, 255, 128)));
                        r.drawRect(box, svg::StrokeParams{});
                        r.popMaskCompositeLayer();
                        r.transitionMaskToContent();
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                        r.popMask();
                      });

  constexpr std::string_view kPrecompBounds = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":40,"h":40,
    "assets":[{"id":"big","w":200,"h":200,"layers":[
      {"ind":1,"ty":1,"sw":200,"sh":200,"sc":"#00ff00","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
       "masksProperties":[{"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[200,0],[200,200],[0,200]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}]}
    ]}],
    "layers":[{"ind":1,"ty":0,"refId":"big","w":200,"h":200,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[20,20]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kPrecompBounds)), 40, 40,
                      "lottie_anim_r3_precomp_bounds",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 255, 0, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kMaskedBlendOrder = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#0000ff","bm":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
       "masksProperties":[{"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}]},
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kMaskedBlendOrder)), 32, 32,
                      "lottie_anim_r3_masked_multiply",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 0, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kMattedBlendOrder = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#0000ff","bm":1,"tt":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":3,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kMattedBlendOrder)), 32, 32,
                      "lottie_anim_r3_matted_multiply",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(0, 0, 0, 255)));
                        r.drawRect(box, svg::StrokeParams{});
                      });
}

TEST(LottieAnimationTest, HandlesRound4FirstMaskRepeaterTrailingTrimAndOpacityStopCount) {
  constexpr std::string_view kFirstZeroOpacityAddThenIntersect = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":0},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"i","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kFirstZeroOpacityAddThenIntersect)), 32, 32,
                      "lottie_anim_r4_first_zero_mask_intersect",
                      [](svg::RendererInterface&, const Box2d&) {});

  constexpr std::string_view kStrokeRepeaterTrailingTrimZero = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,8],[50,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,14]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":0},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kStrokeRepeaterTrailingTrimZero)), 64, 32,
                      "lottie_anim_r4_stroke_repeater_trim_zero",
                      [](svg::RendererInterface&, const Box2d&) {});

  constexpr std::string_view kStrokeRepeaterTrailingTrimHalf = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,8],[50,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,14]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kStrokeRepeaterTrailingTrimHalf)), 64, 32,
      "lottie_anim_r4_stroke_repeater_trim_half", [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path l1 = PathBuilder().moveTo({10, 8}).lineTo({30, 8}).build();
        const Path l2 = PathBuilder().moveTo({10, 22}).lineTo({30, 22}).build();
        r.drawPath(svg::PathShape{.path = &l1}, stroke);
        r.drawPath(svg::PathShape{.path = &l2}, stroke);
      });

  constexpr std::string_view kExtraOpacityStopsGradient = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,16]},"s":{"a":0,"k":[64,32]}},
        {"ty":"gf","t":1,"o":{"a":0,"k":100},"s":{"a":0,"k":[0,16]},"e":{"a":0,"k":[64,16]},
         "g":{"p":2,"k":{"a":0,"k":[0,1,0,0,1,1,0,0,0,1,0.5,0.5,1,1]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kExtraOpacityStopsGradient)), 64, 32,
      "lottie_anim_r4_extra_opacity_stops_gradient",
      [](svg::RendererInterface& r, const Box2d& box) {
        auto gradient = std::make_shared<svg::InlineGradient>();
        gradient->start = Vector2d(0, 16);
        gradient->end = Vector2d(64, 16);
        gradient->stops = {
            {.offset = 0.0f, .color = css::Color(css::RGBA(255, 0, 0, 255)), .opacity = 1.0f},
            {.offset = 0.5f, .color = css::Color(css::RGBA(255, 0, 0, 255)), .opacity = 0.5f},
            {.offset = 1.0f, .color = css::Color(css::RGBA(255, 0, 0, 255)), .opacity = 1.0f},
        };
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = gradient;
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(box, svg::StrokeParams{});
      });
}

TEST(LottieAnimationTest, HandlesRound5SubgroupTrailingTrimAndInvertedSubtractMask) {
  constexpr std::string_view kGroupTrailingTrimZero = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,16],[50,16]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":0},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kGroupTrailingTrimZero)), 64, 32,
                      "lottie_anim_r5_group_trim_zero",
                      [](svg::RendererInterface&, const Box2d&) {});

  constexpr std::string_view kGroupTrailingTrimHalf = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,16],[50,16]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kGroupTrailingTrimHalf)), 64, 32, "lottie_anim_r5_group_trim_half",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path line = PathBuilder().moveTo({10, 16}).lineTo({30, 16}).build();
        r.drawPath(svg::PathShape{.path = &line}, stroke);
      });

  constexpr std::string_view kAddThenInvertedSubtractFull = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"s","inv":true,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[16,0],[16,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAddThenInvertedSubtractFull)), 32, 32,
                      "lottie_anim_r5_inverted_subtract_full",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({0, 0}, {16, 32}), svg::StrokeParams{});
                      });

  constexpr std::string_view kAddThenInvertedSubtractPartialOpacity = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"s","inv":true,"o":{"a":0,"k":40},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[16,0],[16,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAddThenInvertedSubtractPartialOpacity)), 32, 32,
                      "lottie_anim_r5_inverted_subtract_partial_opacity",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 255)));
                        r.drawRect(Box2d({0, 0}, {16, 32}), svg::StrokeParams{});
                        r.setPaint(SolidFillPaint(box, css::RGBA(255, 0, 0, 153)));
                        r.drawRect(Box2d({16, 0}, {32, 32}), svg::StrokeParams{});
                      });

  constexpr std::string_view kAddThenEmptyInvertedSubtract = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"s","inv":true,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[],"i":[],"o":[]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAddThenEmptyInvertedSubtract)), 32, 32,
                      "lottie_anim_r5_empty_inverted_subtract",
                      [](svg::RendererInterface&, const Box2d&) {});
}

TEST(LottieAnimationTest, HandlesRound6ZeroOpacityInvertedIntersectWrappedJoinAndCrossScopeTrim) {
  constexpr std::string_view kAddThenZeroOpacityInvertedIntersect = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"i","inv":true,"o":{"a":0,"k":0},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[16,0],[16,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAddThenZeroOpacityInvertedIntersect)), 32, 32,
                      "lottie_anim_r6_zero_opacity_inv_intersect",
                      [](svg::RendererInterface&, const Box2d&) {});

  const Path closedRect = PathBuilder()
                              .moveTo({12, 12})
                              .lineTo({52, 12})
                              .lineTo({52, 52})
                              .lineTo({12, 52})
                              .closePath()
                              .build();
  const auto countMoveTos = [](const Path& path) {
    int count = 0;
    for (const Path::Command& cmd : path.commands()) {
      if (cmd.verb == Path::Verb::MoveTo) {
        ++count;
      }
    }
    return count;
  };
  const Path wrappedSingle = TrimPath(closedRect, 0.0, 50.0, 270.0, 256u);
  EXPECT_EQ(countMoveTos(wrappedSingle), 1);
  const std::vector<IndexedTrimmedPath> wrappedIndexed =
      TrimIndexedPaths(std::span<const Path>(&closedRect, 1u), std::array<std::size_t, 1>{0u}, 0.0,
                       50.0, 270.0, true, 256u);
  ASSERT_EQ(wrappedIndexed.size(), 1u);
  EXPECT_EQ(countMoveTos(wrappedIndexed[0].path), 1);

  constexpr std::string_view kWrappedCornerTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":true,"v":[[12,12],[52,12],[52,52],[12,52]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":270},"m":1},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":8},"lc":1,"lj":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kWrappedCornerTrim)), 64, 64, "lottie_anim_r6_wrapped_corner_join",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 8.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path corner =
            PathBuilder().moveTo({12, 52}).lineTo({12, 12}).lineTo({52, 12}).build();
        r.drawPath(svg::PathShape{.path = &corner}, stroke);
      });

  constexpr std::string_view kCrossScopeSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,10],[56,10]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,22],[56,22]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":50}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kCrossScopeSharedTrim)), 64, 32,
      "lottie_anim_r6_cross_scope_shared_trim", [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path first = PathBuilder().moveTo({8, 10}).lineTo({56, 10}).build();
        r.drawPath(svg::PathShape{.path = &first}, stroke);
      });
}

TEST(LottieAnimationTest, HandlesRound7SharedTrimGroupsOrderAndClosedContour) {
  constexpr std::string_view kTwoPaintedGroupsSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,10],[56,10]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,22],[56,22]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kTwoPaintedGroupsSharedTrim)), 64, 32,
                      "lottie_anim_r7_two_painted_groups_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path first = PathBuilder().moveTo({8, 10}).lineTo({56, 10}).build();
                        r.drawPath(svg::PathShape{.path = &first}, stroke);
                      });

  constexpr std::string_view kPaintedRepeaterSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,10],[56,10]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kPaintedRepeaterSharedTrim)), 64, 32,
                      "lottie_anim_r7_painted_repeater_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path first = PathBuilder().moveTo({8, 10}).lineTo({56, 10}).build();
                        r.drawPath(svg::PathShape{.path = &first}, stroke);
                      });

  constexpr std::string_view kAlternatingScopesSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":40,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,8],[56,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,20],[56,20]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":50}}
        ]},
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,32],[56,32]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAlternatingScopesSharedTrim)), 64, 40,
                      "lottie_anim_r7_alternating_scopes_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path lineA = PathBuilder().moveTo({8, 8}).lineTo({56, 8}).build();
                        r.drawPath(svg::PathShape{.path = &lineA}, stroke);
                        r.pushIsolatedLayer(0.5, svg::MixBlendMode::Normal);
                        const Path lineB = PathBuilder().moveTo({8, 20}).lineTo({32, 20}).build();
                        r.drawPath(svg::PathShape{.path = &lineB}, stroke);
                        r.popIsolatedLayer();
                      });

  const Path rectA = PathBuilder().addRect(Box2d::WithSize(Vector2d(20.0, 20.0))).build();
  const Path rectB = PathBuilder().addRect(Box2d({30.0, 0.0}, {50.0, 20.0})).build();
  const std::array<Path, 2> bothRects{rectA, rectB};
  const std::array<std::size_t, 2> indices{0u, 1u};
  const std::vector<IndexedTrimmedPath> half =
      TrimIndexedPaths(bothRects, indices, 0.0, 50.0, 0.0, true, 256u);
  ASSERT_EQ(half.size(), 1u);
  bool hasClose = false;
  for (const Path::Command& cmd : half[0].path.commands()) {
    if (cmd.verb == Path::Verb::ClosePath) {
      hasClose = true;
    }
  }
  EXPECT_TRUE(hasClose);

  constexpr std::string_view kScaledRepeaterSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":40,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,8],[20,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[200,200]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kScaledRepeaterSharedTrim)), 64, 40,
      "lottie_anim_r7_scaled_repeater_shared_trim",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path copy0 = PathBuilder().moveTo({0, 8}).lineTo({20, 8}).build();
        r.drawPath(svg::PathShape{.path = &copy0}, stroke);
        r.pushTransform(Transform2d::Scale(2.0) * Transform2d::Translate(0.0, 12.0));
        const Path copy1 = PathBuilder().moveTo({0, 8}).lineTo({5, 8}).build();
        r.drawPath(svg::PathShape{.path = &copy1}, stroke);
        r.popTransform();
      });
}

TEST(LottieAnimationTest, HandlesRound8ScaledGroupRepeaterSiblingsMaskBudgetAndFractionalScale) {
  constexpr std::string_view kScaledGroupSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,8],[25,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":2},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[200,200]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kScaledGroupSharedTrim)), 64, 32,
      "lottie_anim_r8_scaled_group_shared_trim", [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path line = PathBuilder().moveTo({0, 16}).lineTo({25, 16}).build();
        r.drawPath(svg::PathShape{.path = &line}, stroke);
      });

  constexpr std::string_view kRepeaterWithSiblingGroupSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":40,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,8],[48,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[8,32],[48,32]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kRepeaterWithSiblingGroupSharedTrim)), 64, 40,
                      "lottie_anim_r8_repeater_sibling_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path copy0 = PathBuilder().moveTo({8, 8}).lineTo({48, 8}).build();
                        const Path copy1 = PathBuilder().moveTo({8, 20}).lineTo({28, 20}).build();
                        r.drawPath(svg::PathShape{.path = &copy0}, stroke);
                        r.drawPath(svg::PathShape{.path = &copy1}, stroke);
                      });

  constexpr std::string_view kMaskBudget = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  LottieLimits limits;
  limits.maxDrawCallsPerFrame = 1u;
  Player budgetPlayer(RequireAnimation(kMaskBudget, limits));
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(renderer, NotNull());
  renderer->beginFrame({.size = Vector2d(32.0, 32.0), .devicePixelRatio = 1.0});
  EXPECT_FALSE(budgetPlayer.render(*renderer, Box2d::WithSize(Vector2d(32.0, 32.0))));
  renderer->endFrame();

  TransformProps repTransform;
  repTransform.scale.staticValue = Vector2d(200.0, 200.0);
  const Vector2d posHalf =
      EvaluateRepeaterCopyTransform(repTransform, 0.0, 0.5).transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(posHalf.x, 1.5, 1e-9);
  const Vector2d negHalf =
      EvaluateRepeaterCopyTransform(repTransform, 0.0, -0.5).transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(negHalf.x, 1.0 / 1.5, 1e-9);
  const Vector2d posOneAndHalf =
      EvaluateRepeaterCopyTransform(repTransform, 0.0, 1.5).transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(posOneAndHalf.x, 3.0, 1e-9);
  const Vector2d negOneAndHalf =
      EvaluateRepeaterCopyTransform(repTransform, 0.0, -1.5).transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(negOneAndHalf.x, 1.0 / 3.0, 1e-9);
}

TEST(LottieAnimationTest, HandlesRound9AnisotropicTrimMatteChainAndDarkenMode) {
  constexpr std::string_view kAnisotropicGroupSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":40,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,8],[24,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[24,8],[24,32]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[200,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAnisotropicGroupSharedTrim)), 64, 40,
                      "lottie_anim_r9_anisotropic_group_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path line = PathBuilder().moveTo({0, 8}).lineTo({36, 8}).build();
                        r.drawPath(svg::PathShape{.path = &line}, stroke);
                      });

  constexpr std::string_view kAnisotropicRepeaterSharedTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":40,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,4],[16,4]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[16,4],[16,12]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":2,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,20]},"s":{"a":0,"k":[200,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kAnisotropicRepeaterSharedTrim)), 64, 40,
                      "lottie_anim_r9_anisotropic_repeater_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path copy0H = PathBuilder().moveTo({0, 4}).lineTo({16, 4}).build();
                        const Path copy0V = PathBuilder().moveTo({16, 4}).lineTo({16, 12}).build();
                        const Path copy1H = PathBuilder().moveTo({0, 24}).lineTo({8, 24}).build();
                        r.drawPath(svg::PathShape{.path = &copy0H}, stroke);
                        r.drawPath(svg::PathShape{.path = &copy0V}, stroke);
                        r.drawPath(svg::PathShape{.path = &copy1H}, stroke);
                      });

  constexpr std::string_view kMatteChain = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":3,"ty":1,"sw":16,"sh":32,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ffffff","td":1,"tt":1,"tp":3,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","tt":1,"tp":2,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kMatteChain)), 32, 32, "lottie_anim_r9_matte_chain",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(Box2d::WithSize(Vector2d(16.0, 32.0)), svg::StrokeParams{});
                      });

  constexpr std::string_view kMatteCycle = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ffffff","td":1,"tt":1,"tp":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","tt":1,"tp":2,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  Player cyclePlayer(RequireAnimation(kMatteCycle));
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(renderer, NotNull());
  renderer->beginFrame({.size = Vector2d(32.0, 32.0), .devicePixelRatio = 1.0});
  EXPECT_FALSE(cyclePlayer.render(*renderer, Box2d::WithSize(Vector2d(32.0, 32.0))));
  renderer->endFrame();

  constexpr std::string_view kDarkenMask = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"d","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  const auto* darkenData = reinterpret_cast<const std::uint8_t*>(kDarkenMask.data());
  const auto darkenResult =
      Animation::FromJson(std::span<const std::uint8_t>(darkenData, kDarkenMask.size()));
  ASSERT_THAT(darkenResult, VariantWith<LottieError>(
                                Field(&LottieError::code, LottieError::Code::UnsupportedFeature)));

  constexpr std::string_view kDifferenceMask = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"a","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[32,0],[32,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}},
        {"mode":"f","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[16,0],[16,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kDifferenceMask)), 32, 32,
                      "lottie_anim_r9_difference_mask",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.pushTransform(Transform2d::Translate(16.0, 0.0));
                        r.drawRect(Box2d::WithSize(Vector2d(16.0, 32.0)), svg::StrokeParams{});
                        r.popTransform();
                      });
}

TEST(LottieAnimationTest, HandlesRound10MultiLevelRepeaterSharedTrims) {
  constexpr std::string_view kInnerFullOuterHalf = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":48,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,4],[24,4]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":2},"lc":1,"lj":1},
          {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":2,
           "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
          {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":100},"o":{"a":0,"k":0},"m":2},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[200,200]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kInnerFullOuterHalf)), 64, 48,
                      "lottie_anim_r10_repeater_inner_full_outer_half",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path line = PathBuilder().moveTo({0, 8}).lineTo({48, 8}).build();
                        r.drawPath(svg::PathShape{.path = &line}, stroke);
                      });

  constexpr std::string_view kInnerHalfOuterHalfAnisotropic = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":48,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"gr","it":[
          {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,8],[24,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
          {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
          {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":2,
           "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}},
          {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2},
          {"ty":"tr","a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[200,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
        ]},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":50},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kInnerHalfOuterHalfAnisotropic)), 64, 48,
                      "lottie_anim_r10_repeater_inner_half_outer_half",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path line = PathBuilder().moveTo({0, 8}).lineTo({24, 8}).build();
                        r.drawPath(svg::PathShape{.path = &line}, stroke);
                      });
}

TEST(LottieAnimationTest, ChargesInvertedLumaMatteBackgroundDrawAgainstBudget) {
  constexpr std::string_view kInvertedLumaMatte = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":2,"ty":1,"sw":16,"sh":32,"sc":"#ffffff","td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","tt":4,"tp":2,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  const Box2d target = Box2d::WithSize(Vector2d(32.0, 32.0));
  const svg::RenderViewport viewport{.size = Vector2d(32.0, 32.0), .devicePixelRatio = 1.0};

  LottieLimits tightLimits;
  tightLimits.maxDrawCallsPerFrame = 3u;
  Player tightPlayer(RequireAnimation(kInvertedLumaMatte, tightLimits));
  std::unique_ptr<svg::RendererInterface> renderer = svg::CreateActiveRendererInstance();
  ASSERT_THAT(renderer, NotNull());
  renderer->beginFrame(viewport);
  EXPECT_FALSE(tightPlayer.render(*renderer, target));
  renderer->endFrame();

  LottieLimits exactLimits;
  exactLimits.maxDrawCallsPerFrame = 4u;
  Player exactPlayer(RequireAnimation(kInvertedLumaMatte, exactLimits));
  renderer->beginFrame(viewport);
  EXPECT_TRUE(exactPlayer.render(*renderer, target));
  renderer->endFrame();
}

TEST(LottieAnimationTest, HandlesRound12RepeaterOffsetScaleOrderAndPaintBlendModes) {
  TransformProps negOffsetScale;
  negOffsetScale.scale.staticValue = Vector2d(200.0, 200.0);
  const Vector2d copy0 = EvaluateRepeaterCopyTransform(negOffsetScale, 0.0, -0.5, 0.0)
                             .transformPosition(Vector2d(1.0, 0.0));
  const Vector2d copy1 = EvaluateRepeaterCopyTransform(negOffsetScale, 0.0, -0.5, 1.0)
                             .transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(copy0.x, 2.0 / 3.0, 1e-9);
  EXPECT_NEAR(copy1.x, 4.0 / 3.0, 1e-9);

  TransformProps rotateBeforeScale;
  rotateBeforeScale.scale.staticValue = Vector2d(200.0, 100.0);
  rotateBeforeScale.rotationDeg.staticValue = 90.0;
  const Vector2d rotated = EvaluateRepeaterCopyTransform(rotateBeforeScale, 0.0, 1.0, 0.0)
                               .transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(rotated.x, 0.0, 1e-9);
  EXPECT_NEAR(rotated.y, 1.0, 1e-9);

  constexpr std::string_view kRepeaterNegOffsetRender = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":40,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,8],[18,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":-0.5},"m":2,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[200,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kRepeaterNegOffsetRender)), 64, 40,
      "lottie_anim_r12_repeater_neg_offset", [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path line0 = PathBuilder().moveTo({0, 2}).lineTo({12, 2}).build();
        const Path line1 = PathBuilder().moveTo({0, 14}).lineTo({24, 14}).build();
        r.drawPath(svg::PathShape{.path = &line0}, stroke);
        r.drawPath(svg::PathShape{.path = &line1}, stroke);
      });

  constexpr std::string_view kGradientFillBlendMultiply = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":1,"ty":4,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
       "shapes":[
         {"ty":"rc","p":{"a":0,"k":[16,16]},"s":{"a":0,"k":[32,32]},"r":{"a":0,"k":0}},
         {"ty":"gf","t":1,"bm":1,"o":{"a":0,"k":100},"s":{"a":0,"k":[0,0]},"e":{"a":0,"k":[32,0]},
          "g":{"p":2,"k":{"a":0,"k":[0,0,0,1,1,0,0,1]}}}
       ]},
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kGradientFillBlendMultiply)), 32, 32,
                      "lottie_anim_r12_gradient_fill_multiply",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kGradientStrokeBlendMultiply = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":1,"ty":4,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
       "shapes":[
         {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[0,16],[32,16]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
         {"ty":"gs","t":1,"bm":1,"o":{"a":0,"k":100},"w":{"a":0,"k":32},"lc":1,"lj":1,
          "s":{"a":0,"k":[0,0]},"e":{"a":0,"k":[32,0]},"g":{"p":2,"k":{"a":0,"k":[0,0,0,1,1,0,0,1]}}}
       ]},
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kGradientStrokeBlendMultiply)), 32, 32,
                      "lottie_anim_r12_gradient_stroke_multiply",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kSolidFillStrokeBlendMultiply = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":1,"ty":4,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
       "shapes":[
         {"ty":"rc","p":{"a":0,"k":[8,16]},"s":{"a":0,"k":[16,32]},"r":{"a":0,"k":0}},
         {"ty":"fl","bm":1,"c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100}}
       ]},
      {"ind":2,"ty":4,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
       "shapes":[
         {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[16,16],[32,16]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
         {"ty":"st","bm":1,"c":{"a":0,"k":[0,0,1,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":32},"lc":1,"lj":1}
       ]},
      {"ind":3,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kSolidFillStrokeBlendMultiply)), 32, 32,
                      "lottie_anim_r12_solid_paint_multiply",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(0, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(box, svg::StrokeParams{});
                      });
}

TEST(LottieAnimationTest, HandlesRound13AboveOrderRepeaterOpacityProgression) {
  constexpr std::string_view kAbovePaintedOpacity = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":40,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[8,16]},"s":{"a":0,"k":[12,16]},"r":{"a":0,"k":0}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":2,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[20,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":0}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kAbovePaintedOpacity)), 40, 32,
      "lottie_anim_r13_above_painted_opacity", [](svg::RendererInterface& r, const Box2d& box) {
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(Box2d(Vector2d(22.0, 8.0), Vector2d(34.0, 24.0)), svg::StrokeParams{});
      });

  constexpr std::string_view kBelowPaintedOpacity = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":40,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[8,16]},"s":{"a":0,"k":[12,16]},"r":{"a":0,"k":0}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[20,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":0}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kBelowPaintedOpacity)), 40, 32,
      "lottie_anim_r13_below_painted_opacity", [](svg::RendererInterface& r, const Box2d& box) {
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(Box2d(Vector2d(2.0, 8.0), Vector2d(14.0, 24.0)), svg::StrokeParams{});
      });

  constexpr std::string_view kAboveCollectedOpacityWithTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":40,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[4,8],[24,8]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":2,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":0}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":75},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kAboveCollectedOpacityWithTrim)), 40, 32,
      "lottie_anim_r13_above_opacity_trim", [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path line = PathBuilder().moveTo({4, 20}).lineTo({14, 20}).build();
        r.drawPath(svg::PathShape{.path = &line}, stroke);
      });

  constexpr std::string_view kAboveCollectedGeometryThenFill = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":40,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[8,16]},"s":{"a":0,"k":[12,16]},"r":{"a":0,"k":0}},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":2,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[20,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":0}}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kAboveCollectedGeometryThenFill)), 40, 32,
      "lottie_anim_r13_above_collected_fill", [](svg::RendererInterface& r, const Box2d& box) {
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(Box2d(Vector2d(22.0, 8.0), Vector2d(34.0, 24.0)), svg::StrokeParams{});
      });
}

TEST(LottieAnimationTest, HandlesRound14PrimitiveOriginsOpenWrapColorEaseAndShapeLimits) {
  constexpr std::string_view kTrimmedEllipseTopOrigin = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"el","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[40,40]}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":25},"o":{"a":0,"k":0},"m":1},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kTrimmedEllipseTopOrigin)), 64, 64,
      "lottie_anim_r14_ellipse_top_origin_trim", [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        constexpr double k = 0.5522847498307936 * 20.0;
        const Path arc = PathBuilder()
                             .moveTo({32.0, 12.0})
                             .curveTo({32.0 + k, 12.0}, {52.0, 32.0 - k}, {52.0, 32.0})
                             .build();
        r.drawPath(svg::PathShape{.path = &arc}, stroke);
      });

  constexpr std::string_view kTrimmedRectTopRightOrigin = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[32,32]},"s":{"a":0,"k":[40,40]},"r":{"a":0,"k":0}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":25},"o":{"a":0,"k":0},"m":1},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kTrimmedRectTopRightOrigin)), 64, 64,
      "lottie_anim_r14_rect_top_right_origin_trim",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::StrokeParams stroke;
        stroke.strokeWidth = 4.0;
        stroke.lineCap = svg::StrokeLinecap::Butt;
        stroke.lineJoin = svg::StrokeLinejoin::Miter;
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::None{};
        paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        r.setPaint(paint);
        const Path edge = PathBuilder().moveTo({52.0, 12.0}).lineTo({52.0, 52.0}).build();
        r.drawPath(svg::PathShape{.path = &edge}, stroke);
      });

  const Path openCoincident =
      PathBuilder().moveTo({0.0, 0.0}).lineTo({100.0, 0.0}).lineTo({0.0, 0.0}).build();
  const Path openWrapped = TrimPath(openCoincident, 0.0, 50.0, 270.0, 1024u);
  int openMoveCount = 0;
  for (const Path::Command& cmd : openWrapped.commands()) {
    if (cmd.verb == Path::Verb::MoveTo) {
      ++openMoveCount;
    }
  }
  EXPECT_EQ(openMoveCount, 2);

  const std::array<Path, 1> indexedOpen{openCoincident};
  const std::array<std::size_t, 1> slots{0u};
  const std::vector<IndexedTrimmedPath> indexedWrapped =
      TrimIndexedPathsInWindow(indexedOpen, slots, 0.0, 50.0, 270.0, 0.0, 200.0, 1024u);
  ASSERT_EQ(indexedWrapped.size(), 1u);
  int indexedMoveCount = 0;
  for (const Path::Command& cmd : indexedWrapped[0].path.commands()) {
    if (cmd.verb == Path::Verb::MoveTo) {
      ++indexedMoveCount;
    }
  }
  EXPECT_EQ(indexedMoveCount, 2);

  Property<Color4d> colorProp;
  colorProp.animated = true;
  Keyframe<Color4d> k0;
  k0.timeFrame = 0.0;
  k0.startValue = Color4d{0.0, 0.0, 0.0, 1.0};
  k0.easeOut = Vector2d(0.0, 0.0);
  k0.easeIn = Vector2d(1.0, 1.0);
  k0.easeOutY = Vector2d(0.0, 1.0);
  k0.easeInY = Vector2d(1.0, 1.0);
  k0.easeOutZ = Vector2d(0.0, 0.0);
  k0.easeInZ = Vector2d(1.0, 0.0);
  Keyframe<Color4d> k1;
  k1.timeFrame = 10.0;
  k1.startValue = Color4d{1.0, 1.0, 1.0, 1.0};
  colorProp.keyframes = {k0, k1};
  const Color4d mid = EvaluateColor(colorProp, 5.0);
  EXPECT_NEAR(mid.r, 0.5, 1e-6);
  EXPECT_NEAR(mid.g, 0.875, 1e-6);
  EXPECT_NEAR(mid.b, 0.125, 1e-6);

  constexpr std::string_view kColorEaseRender = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":10,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":10,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[16,16]},"s":{"a":0,"k":[32,32]},"r":{"a":0,"k":0}},
        {"ty":"fl","o":{"a":0,"k":100},"c":{"a":1,"k":[
          {"t":0,"s":[0,0,0,1],"o":{"x":[0,0,0],"y":[0,1,0]},"i":{"x":[1,1,1],"y":[1,1,0]}},
          {"t":10,"s":[1,1,1,1]}
        ]}}
      ]
    }]
  })";
  Player colorEasePlayer(RequireAnimation(kColorEaseRender));
  colorEasePlayer.setFrame(5.0);
  ExpectMatchesOracle(colorEasePlayer, 32, 32, "lottie_anim_r14_color_channel_ease",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill =
                            svg::PaintServer::Solid(css::Color(css::RGBA(128, 223, 32, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(box, svg::StrokeParams{});
                      });

  constexpr std::string_view kInheritedShapeLimit = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[{"ty":"sh","ks":{"a":1,"k":[
        {"t":0,"s":{"c":true,"v":[[0,0],[10,0],[10,10],[0,10]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}},
        {"t":10},
        {"t":20}
      ]}}]
    }]
  })";
  LottieLimits tightVertLimits;
  tightVertLimits.maxTotalVertices = 8u;
  const auto* limitData = reinterpret_cast<const std::uint8_t*>(kInheritedShapeLimit.data());
  const auto limitResult = Animation::FromJson(
      std::span<const std::uint8_t>(limitData, kInheritedShapeLimit.size()), tightVertLimits);
  ASSERT_THAT(limitResult, VariantWith<LottieError>(
                               Field(&LottieError::code, LottieError::Code::LimitExceeded)));
}

TEST(LottieAnimationTest, HandlesRound15SubpathBoundariesAndImplicitMattesWithoutTd) {
  const Path openSquare = PathBuilder()
                              .moveTo({0.0, 0.0})
                              .lineTo({100.0, 0.0})
                              .lineTo({100.0, 100.0})
                              .lineTo({0.0, 100.0})
                              .lineTo({0.0, 0.0})
                              .build();
  const Path firstTrim = TrimPath(openSquare, 0.0, 50.0, 270.0, 1024u);
  const Path secondTrim = TrimPath(firstTrim, 0.0, 75.0, 0.0, 1024u);
  int moveCount = 0;
  for (const Path::Command& cmd : secondTrim.commands()) {
    if (cmd.verb == Path::Verb::MoveTo) {
      ++moveCount;
    }
  }
  EXPECT_EQ(moveCount, 2);

  const std::array<Path, 1> indexedFirst{firstTrim};
  const std::array<std::size_t, 1> slots{0u};
  const std::vector<IndexedTrimmedPath> indexedSecond =
      TrimIndexedPathsInWindow(indexedFirst, slots, 0.0, 75.0, 0.0, 0.0, 200.0, 1024u);
  ASSERT_EQ(indexedSecond.size(), 1u);
  int indexedMoveCount = 0;
  for (const Path::Command& cmd : indexedSecond[0].path.commands()) {
    if (cmd.verb == Path::Verb::MoveTo) {
      ++indexedMoveCount;
    }
  }
  EXPECT_EQ(indexedMoveCount, 2);

  constexpr std::string_view kImplicitMatteWithoutTd = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":1,"ty":1,"sw":16,"sh":32,"sc":"#ffffff","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","tt":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kImplicitMatteWithoutTd)), 32, 32,
                      "lottie_anim_r15_implicit_matte_no_td",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(Box2d::WithSize(Vector2d(16.0, 32.0)), svg::StrokeParams{});
                      });
}

TEST(LottieAnimationTest, HandlesRound16LightenMaskRejectionAndSkewAxisSigns) {
  constexpr std::string_view kLightenMask = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{
      "ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "masksProperties":[
        {"mode":"l","inv":false,"o":{"a":0,"k":100},
         "pt":{"a":0,"k":{"c":true,"v":[[0,0],[16,0],[16,32],[0,32]],"i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]]}}}
      ]
    }]
  })";
  const auto* lightenData = reinterpret_cast<const std::uint8_t*>(kLightenMask.data());
  const auto lightenResult =
      Animation::FromJson(std::span<const std::uint8_t>(lightenData, kLightenMask.size()));
  ASSERT_THAT(lightenResult, VariantWith<LottieError>(
                                 Field(&LottieError::code, LottieError::Code::UnsupportedFeature)));

  TransformProps skewProps;
  skewProps.skewDeg.staticValue = 45.0;
  skewProps.skewAxisDeg.staticValue = 45.0;
  const Vector2d skewed = EvaluateTransform(skewProps, 0.0).transformPosition(Vector2d(1.0, 0.0));
  EXPECT_NEAR(skewed.x, 0.5, 1e-9);
  EXPECT_NEAR(skewed.y, 0.5, 1e-9);
}

TEST(LottieAnimationTest, HandlesRound17RepeaterOffsetKeyframeEndPrecompTailAndLumaMatteIsolation) {
  constexpr std::string_view kLargeRepeaterOffset = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":220,"h":16,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[4,8]},"s":{"a":0,"k":[8,8]},"r":{"a":0,"k":0}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}},
        {"ty":"rp","c":{"a":0,"k":1},"o":{"a":0,"k":200},"m":2,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[1,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":100}}}
      ]
    }]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kLargeRepeaterOffset)), 220, 16,
      "lottie_anim_r17_large_repeater_offset", [](svg::RendererInterface& r, const Box2d& box) {
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(Box2d(Vector2d(200.0, 4.0), Vector2d(208.0, 12.0)), svg::StrokeParams{});
      });

  constexpr std::string_view kNextStartBeatsLegacyEnd = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":10,"w":220,"h":16,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":10,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},
            "p":{"a":1,"k":[
              {"t":0,"s":[0,8],"e":[100,8]},
              {"t":10,"s":[200,8]}
            ]},
            "s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[4,0]},"s":{"a":0,"k":[8,8]},"r":{"a":0,"k":0}},
        {"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100}}
      ]
    }]
  })";
  Player nextStartPlayer(RequireAnimation(kNextStartBeatsLegacyEnd));
  nextStartPlayer.setFrame(5.0);
  ExpectMatchesOracle(nextStartPlayer, 220, 16, "lottie_anim_r17_next_start_precedence",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        paint.stroke = svg::PaintServer::None{};
                        r.setPaint(paint);
                        r.drawRect(Box2d(Vector2d(100.0, 4.0), Vector2d(108.0, 12.0)),
                                   svg::StrokeParams{});
                      });

  constexpr std::string_view kPrecompBlankTail = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":90,"w":32,"h":32,
    "assets":[{"id":"pre","w":32,"h":32,"layers":[
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#00ff00","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]}],
    "layers":[{"ind":1,"ty":0,"refId":"pre","w":32,"h":32,"ip":0,"op":90,"st":0,
      "tm":{"a":0,"k":1.0},
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kPrecompBlankTail)), 32, 32,
                      "lottie_anim_r17_precomp_blank_tail",
                      [](svg::RendererInterface&, const Box2d&) {});

  constexpr std::string_view kMultiplyInvertedLumaMatte = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[
      {"ind":2,"ty":1,"sw":32,"sh":32,"sc":"#ffffff","bm":1,"td":1,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}},
      {"ind":1,"ty":1,"sw":32,"sh":32,"sc":"#ff0000","tt":4,"tp":2,"ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kMultiplyInvertedLumaMatte)), 32, 32,
                      "lottie_anim_r17_multiply_inverted_luma_matte",
                      [](svg::RendererInterface&, const Box2d&) {});
}

TEST(LottieAnimationTest, SelectsLastFrameAtRemappedPrecompEndpoint) {
  constexpr std::string_view kRemapLastFrame = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":320,"h":32,
    "assets":[{"id":"pre","w":320,"h":32,"layers":[
      {"ind":1,"ty":1,"sw":16,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
       "ks":{"a":{"a":0,"k":[0,0]},
             "p":{"a":1,"k":[{"t":0,"s":[0,0]},{"t":30,"s":[300,0]}]},
             "s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}
    ]}],
    "layers":[{"ind":1,"ty":0,"refId":"pre","w":320,"h":32,"ip":0,"op":30,"st":0,
      "tm":{"a":0,"k":1.0},
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}}]
  })";
  ExpectMatchesOracle(
      Player(RequireAnimation(kRemapLastFrame)), 320, 32, "lottie_anim_r18_remap_last_frame",
      [](svg::RendererInterface& r, const Box2d& box) {
        svg::PaintParams paint;
        paint.viewBox = box;
        paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
        paint.stroke = svg::PaintServer::None{};
        r.setPaint(paint);
        r.drawRect(Box2d(Vector2d(290.0, 0.0), Vector2d(306.0, 32.0)), svg::StrokeParams{});
      });
}

TEST(LottieAnimationTest, RejectsGradientOpacityStopsExceedingLimit) {
  constexpr std::string_view kTooManyOpacityStops = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":32,"h":32,
    "layers":[{"ind":1,"ty":4,"ip":0,"op":30,"st":0,"ks":{},
      "shapes":[
        {"ty":"rc","p":{"a":0,"k":[16,16]},"s":{"a":0,"k":[32,32]},"r":{"a":0,"k":0}},
        {"ty":"gf","t":1,"o":{"a":0,"k":100},"s":{"a":0,"k":[0,0]},"e":{"a":0,"k":[32,0]},
         "g":{"p":1,"k":{"a":0,"k":[0,1,0,0,0,1,1,0.5]}}}
      ]}]
  })";
  LottieLimits limits;
  limits.maxGradientStops = 1u;
  const auto result = Animation::FromJson(kTooManyOpacityStops, limits);
  ASSERT_THAT(result, VariantWith<LottieError>(
                          Field(&LottieError::code, LottieError::Code::LimitExceeded)));
}

TEST(LottieAnimationTest, MeasuresZeroOpacityRepeaterCopiesInSharedTrimDomain) {
  constexpr std::string_view kZeroOpacityRepeaterTrim = R"({
    "v":"5.7.0","fr":30,"ip":0,"op":30,"w":120,"h":32,
    "layers":[{
      "ind":1,"ty":4,"ip":0,"op":30,"st":0,
      "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}},
      "shapes":[
        {"ty":"sh","ks":{"a":0,"k":{"c":false,"v":[[10,10],[110,10]],"i":[[0,0],[0,0]],"o":[[0,0],[0,0]]}}},
        {"ty":"st","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"w":{"a":0,"k":4},"lc":1,"lj":1},
        {"ty":"rp","c":{"a":0,"k":2},"o":{"a":0,"k":0},"m":1,
         "tr":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,12]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"so":{"a":0,"k":100},"eo":{"a":0,"k":0}}},
        {"ty":"tm","s":{"a":0,"k":0},"e":{"a":0,"k":75},"o":{"a":0,"k":0},"m":2}
      ]
    }]
  })";
  ExpectMatchesOracle(Player(RequireAnimation(kZeroOpacityRepeaterTrim)), 120, 32,
                      "lottie_anim_r26_zero_opacity_repeater_shared_trim",
                      [](svg::RendererInterface& r, const Box2d& box) {
                        svg::StrokeParams stroke;
                        stroke.strokeWidth = 4.0;
                        stroke.lineCap = svg::StrokeLinecap::Butt;
                        stroke.lineJoin = svg::StrokeLinejoin::Miter;
                        svg::PaintParams paint;
                        paint.viewBox = box;
                        paint.fill = svg::PaintServer::None{};
                        paint.stroke =
                            svg::PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255)));
                        r.setPaint(paint);
                        const Path first = PathBuilder().moveTo({10, 10}).lineTo({110, 10}).build();
                        r.drawPath(svg::PathShape{.path = &first}, stroke);
                      });
}

}  // namespace
}  // namespace donner::lottie
