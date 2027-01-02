#include "donner/engine/render3d/Renderer3D.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/engine/render3d/HeadlessDevice.h"
#include "donner/engine/render3d/MeshPrimitives.h"
#include "donner/engine/render3d/SceneJson.h"
#include "tools/svg_suite/ImageCompare.h"

namespace donner::engine::render3d {
namespace {

constexpr const char* kRedCircleSvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="64" height="64">
      <circle cx="32" cy="32" r="28" fill="#e63946" stroke="#1d2233" stroke-width="4"/>
    </svg>)svg";

constexpr const char* kBlueSquareSvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="64" height="64">
      <rect x="6" y="6" width="52" height="52" rx="8" fill="#2a7fff"/>
    </svg>)svg";

svg_suite::ImageView AsImageView(const RgbaImage& img) {
  return svg_suite::ImageView{static_cast<int>(img.width), static_cast<int>(img.height),
                              static_cast<size_t>(img.width), img.pixels};
}

std::tuple<uint8_t, uint8_t, uint8_t> PixelAt(const RgbaImage& img, uint32_t x, uint32_t y) {
  const size_t idx = (static_cast<size_t>(y) * img.width + x) * 4u;
  return {img.pixels[idx], img.pixels[idx + 1], img.pixels[idx + 2]};
}

Scene3D MakeSimpleLitScene() {
  Scene3D scene;
  scene.camera.projection = Projection::Perspective;
  scene.camera.position = {0.0f, 3.5f, 7.0f};
  scene.camera.target = {0.0f, 0.8f, 0.0f};
  scene.camera.fovYDegrees = 40.0f;

  scene.light.direction = {-0.6f, -0.8f, -0.35f};
  scene.light.lightColor = {1.0f, 1.0f, 1.0f};
  scene.light.shadowColor = {0.45f, 0.55f, 0.85f};
  scene.light.steps = 3;
  scene.light.castShadows = true;
  scene.light.shadowMapSize = 512;

  auto floorMesh = Mesh::Create(
      MakeBox({12.0f, 0.4f, 12.0f}, {0.95f, 0.96f, 0.98f, 1.0f}, {0.75f, 0.82f, 0.92f, 1.0f}));
  auto pillarMesh = Mesh::Create(
      MakeBox({1.6f, 2.2f, 1.6f}, {0.92f, 0.52f, 0.42f, 1.0f}, {0.88f, 0.46f, 0.36f, 1.0f}));
  scene.instances.push_back(MeshInstance{
      .mesh = floorMesh.value(),
      .worldFromModel = Matrix4f::Translate({0, -0.4f, 0}),
      .outlineGroup = 1,
      .receiveDecals = true,
  });
  scene.instances.push_back(MeshInstance{
      .mesh = pillarMesh.value(),
      .worldFromModel = Matrix4f::Translate({-0.6f, 0.0f, 0.0f}) * Matrix4f::RotateY(0.45f),
      .outlineGroup = 2,
  });
  return scene;
}

TEST(MeshValidationTest, RejectsInvalidDataAndLimits) {
  EXPECT_FALSE(Mesh::Create({}).has_value());

  MeshData badIndices = MakePlane(1.0f, 1.0f, {1, 1, 1, 1});
  badIndices.indices.pop_back();
  EXPECT_EQ(Mesh::Create(badIndices).error().code, Render3DErrorCode::InvalidArgument);

  MeshData outOfRange = MakePlane(1.0f, 1.0f, {1, 1, 1, 1});
  outOfRange.indices[0] = 999;
  EXPECT_EQ(Mesh::Create(outOfRange).error().code, Render3DErrorCode::InvalidArgument);

  MeshData nonFinite = MakePlane(1.0f, 1.0f, {1, 1, 1, 1});
  nonFinite.vertices[0].position.x = std::numeric_limits<float>::quiet_NaN();
  EXPECT_EQ(Mesh::Create(nonFinite).error().code, Render3DErrorCode::InvalidArgument);

  MeshData zeroNormal = MakePlane(1.0f, 1.0f, {1, 1, 1, 1});
  zeroNormal.vertices[0].normal = {0, 0, 0};
  EXPECT_EQ(Mesh::Create(zeroNormal).error().code, Render3DErrorCode::InvalidArgument);

  Render3DLimits tinyLimits;
  tinyLimits.maxVerticesPerMesh = 3;
  EXPECT_EQ(Mesh::Create(MakePlane(1.0f, 1.0f, {1, 1, 1, 1}), tinyLimits).error().code,
            Render3DErrorCode::LimitExceeded);

  tinyLimits.maxVerticesPerMesh = 100;
  tinyLimits.maxIndicesPerMesh = 3;
  EXPECT_EQ(Mesh::Create(MakePlane(1.0f, 1.0f, {1, 1, 1, 1}), tinyLimits).error().code,
            Render3DErrorCode::LimitExceeded);
}

TEST(TextureValidationTest, RejectsInvalidSizeAndLimits) {
  const std::vector<uint8_t> fourBytes(4, 255);
  EXPECT_EQ(Texture::FromRgba(0, 1, fourBytes, false).error().code,
            Render3DErrorCode::InvalidArgument);
  EXPECT_EQ(Texture::FromRgba(2, 2, fourBytes, false).error().code,
            Render3DErrorCode::InvalidArgument);

  Render3DLimits limits;
  limits.maxTextureDimension = 4;
  const std::vector<uint8_t> big(8 * 8 * 4, 255);
  EXPECT_EQ(Texture::FromRgba(8, 8, big, false, limits).error().code,
            Render3DErrorCode::LimitExceeded);
}

TEST(SvgTextureCacheTest, RedrawsOnlyWhenSvgOrSizeChangesAndEnforcesLimits) {
  Render3DLimits limits;
  limits.maxSvgTextures = 3;
  limits.maxSvgTextureBytes = 256 * 256 * 4;
  SvgTextureCache cache(limits);

  SvgSource src{"circle", kRedCircleSvg, 0};
  auto t1 = cache.getOrRender(src, 64, 64);
  ASSERT_TRUE(t1.has_value());
  EXPECT_EQ(cache.stats().misses, 1u);
  EXPECT_EQ(cache.stats().hits, 0u);

  // Same SVG and same size -> cache hit, no redraw.
  auto t2 = cache.getOrRender(src, 64, 64);
  ASSERT_TRUE(t2.has_value());
  EXPECT_EQ(t1.value().get(), t2.value().get());
  EXPECT_EQ(cache.stats().misses, 1u);
  EXPECT_EQ(cache.stats().hits, 1u);

  // Size changed -> redraws.
  auto t3 = cache.getOrRender(src, 96, 96);
  ASSERT_TRUE(t3.has_value());
  EXPECT_NE(t1.value().get(), t3.value().get());
  EXPECT_EQ(cache.stats().misses, 2u);

  // SVG revision changed -> redraws.
  src.revision = 1;
  auto t4 = cache.getOrRender(src, 64, 64);
  ASSERT_TRUE(t4.has_value());
  EXPECT_EQ(cache.stats().misses, 3u);
  EXPECT_EQ(cache.stats().entryCount, 3u);

  // Entry count limit reached -> refused.
  src.revision = 2;
  auto overCount = cache.getOrRender(src, 64, 64);
  ASSERT_FALSE(overCount.has_value());
  EXPECT_EQ(overCount.error().code, Render3DErrorCode::LimitExceeded);

  // Byte limit refused.
  cache.clear();
  auto overBytes = cache.getOrRender(src, 512, 512);
  ASSERT_FALSE(overBytes.has_value());
  EXPECT_EQ(overBytes.error().code, Render3DErrorCode::LimitExceeded);
}

TEST(SceneJsonTest, RejectsTraversalAndLimits) {
  const std::string traversalJson = R"json({
    "cards": [{"svgFile": "../secret.svg"}]
  })json";
  auto res = LoadSceneJson(traversalJson, "/tmp");
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, Render3DErrorCode::InvalidArgument);

  const std::string absPathJson = R"json({
    "decals": [{"svgFile": "/etc/passwd"}]
  })json";
  auto res2 = LoadSceneJson(absPathJson, "/tmp");
  ASSERT_FALSE(res2.has_value());
  EXPECT_EQ(res2.error().code, Render3DErrorCode::InvalidArgument);

  Render3DLimits limits;
  limits.maxInstances = 1;
  const std::string tooManyJson = R"json({
    "meshes": [{"name": "b", "type": "box"}],
    "instances": [{"mesh": "b"}, {"mesh": "b"}]
  })json";
  auto res3 = LoadSceneJson(tooManyJson, {}, limits);
  ASSERT_FALSE(res3.has_value());
  EXPECT_EQ(res3.error().code, Render3DErrorCode::LimitExceeded);
}

class Renderer3DGpuTest : public testing::Test {
protected:
  void SetUp() override {
    auto dev = CreateHeadlessDevice();
    if (!dev.has_value()) {
      GTEST_SKIP() << "No headless GPU device available: " << dev.error();
    }
    device_ = std::move(*dev);
  }

  std::unique_ptr<gpu::Device> device_;
};

TEST_F(Renderer3DGpuTest, EnforcesFrameAndSceneLimitsBeforeRendering) {
  Render3DLimits limits;
  limits.maxImageDimension = 256;
  limits.maxSamplesPerAxis = 2;
  limits.maxSamplesPerFrame = 64 * 64 * 4;
  limits.maxInstances = 2;
  limits.maxCards = 1;
  limits.maxDecals = 1;
  limits.maxShadowMapSize = 512;
  limits.maxOutlineWidthPx = 4.0f;

  Renderer3D renderer(*device_, limits);
  Scene3D scene = MakeSimpleLitScene();

  EXPECT_EQ(renderer.render(scene, FrameSettings{512, 64, 1}).error().code,
            Render3DErrorCode::LimitExceeded);
  EXPECT_EQ(renderer.render(scene, FrameSettings{64, 64, 3}).error().code,
            Render3DErrorCode::LimitExceeded);
  EXPECT_EQ(renderer.render(scene, FrameSettings{128, 128, 2}).error().code,
            Render3DErrorCode::LimitExceeded);

  scene.light.shadowMapSize = 1024;
  EXPECT_EQ(renderer.render(scene, FrameSettings{64, 64, 1}).error().code,
            Render3DErrorCode::LimitExceeded);
  scene.light.shadowMapSize = 256;

  scene.outline.widthPx = 8.0f;
  EXPECT_EQ(renderer.render(scene, FrameSettings{64, 64, 1}).error().code,
            Render3DErrorCode::InvalidArgument);
  scene.outline.widthPx = 2.0f;

  scene.instances.push_back(scene.instances.front());
  EXPECT_EQ(renderer.render(scene, FrameSettings{64, 64, 1}).error().code,
            Render3DErrorCode::LimitExceeded);
}

TEST_F(Renderer3DGpuTest, DeterministicRenderAndFeatureComparisons) {
  Renderer3D renderer(*device_);
  const FrameSettings frame{240, 160, 2};
  const Scene3D baseScene = MakeSimpleLitScene();

  auto base1 = renderer.render(baseScene, frame);
  ASSERT_TRUE(base1.has_value()) << base1.error();
  auto base2 = renderer.render(baseScene, frame);
  ASSERT_TRUE(base2.has_value()) << base2.error();

  // Exact identity across identical renders via Donner's pixelmatch helper.
  const svg_suite::ComparisonResult identical =
      svg_suite::CompareImages(AsImageView(*base1), AsImageView(*base2));
  EXPECT_TRUE(identical.passed) << identical.error;
  EXPECT_EQ(identical.mismatchedPixels, 0);

  // Orthographic camera differs from perspective.
  Scene3D orthoScene = baseScene;
  orthoScene.camera.projection = Projection::Orthographic;
  orthoScene.camera.orthoHeight = 6.0f;
  auto orthoImg = renderer.render(orthoScene, frame);
  ASSERT_TRUE(orthoImg.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*base1), AsImageView(*orthoImg)).passed);

  // Disabling shadows changes pixels (flat shadow map casts a visible shadow).
  Scene3D noShadow = baseScene;
  noShadow.light.castShadows = false;
  auto noShadowImg = renderer.render(noShadow, frame);
  ASSERT_TRUE(noShadowImg.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*base1), AsImageView(*noShadowImg)).passed);

  // Disabling outlines changes pixels.
  Scene3D noOutline = baseScene;
  noOutline.outline.enabled = false;
  auto noOutlineImg = renderer.render(noOutline, frame);
  ASSERT_TRUE(noOutlineImg.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*base1), AsImageView(*noOutlineImg)).passed);

  // 2-step vs 3-step toon shading differs.
  Scene3D twoStep = baseScene;
  twoStep.light.steps = 2;
  auto twoStepImg = renderer.render(twoStep, frame);
  ASSERT_TRUE(twoStepImg.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*base1), AsImageView(*twoStepImg)).passed);

  // Disabling rim light changes pixels.
  Scene3D noRim = baseScene;
  noRim.rim.enabled = false;
  auto noRimImg = renderer.render(noRim, frame);
  ASSERT_TRUE(noRimImg.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*base1), AsImageView(*noRimImg)).passed);

  // 1x vs 2x multisampling differs along antialiased edges.
  auto singleSample = renderer.render(baseScene, FrameSettings{240, 160, 1});
  ASSERT_TRUE(singleSample.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*base1), AsImageView(*singleSample)).passed);

  // Banded distance fog shifts distant geometry toward fog.color.
  Scene3D fogScene = baseScene;
  fogScene.fog.enabled = true;
  fogScene.fog.start = 2.0f;
  fogScene.fog.end = 10.0f;
  fogScene.fog.bands = 3;
  fogScene.fog.maxAmount = 0.8f;
  fogScene.fog.color = {0.85f, 0.90f, 0.98f};
  Scene3D noFogScene = fogScene;
  noFogScene.fog.enabled = false;
  auto fogImg = renderer.render(fogScene, frame);
  auto noFogImg = renderer.render(noFogScene, frame);
  ASSERT_TRUE(fogImg.has_value());
  ASSERT_TRUE(noFogImg.has_value());
  EXPECT_FALSE(svg_suite::CompareImages(AsImageView(*fogImg), AsImageView(*noFogImg)).passed);
}

TEST_F(Renderer3DGpuTest, TexturedMeshSamplesUvCoordinates) {
  Renderer3D renderer(*device_);
  // 2x2 texture: left column bright red, right column bright green.
  const std::vector<uint8_t> texBytes = {
      255, 0, 0, 255, 0, 255, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255,
  };
  auto tex = Texture::FromRgba(2, 2, texBytes, false);
  ASSERT_TRUE(tex.has_value());

  Scene3D scene;
  scene.camera.position = {0.0f, 4.0f, 0.01f};
  scene.camera.target = {0.0f, 0.0f, 0.0f};
  scene.camera.up = {0.0f, 0.0f, -1.0f};
  scene.light.castShadows = false;
  scene.fog.enabled = false;
  scene.outline.enabled = false;

  auto plane = Mesh::Create(MakePlane(4.0f, 4.0f, {1, 1, 1, 1}));
  scene.instances.push_back(MeshInstance{
      .mesh = plane.value(),
      .texture = tex.value(),
      .lit = false,
      .outline = false,
  });

  auto img = renderer.render(scene, FrameSettings{64, 64, 1});
  ASSERT_TRUE(img.has_value()) << img.error();
  const auto [lr, lg, lb] = PixelAt(*img, 14, 32);
  const auto [rr, rg, rb] = PixelAt(*img, 50, 32);
  EXPECT_GT(lr, 200);
  EXPECT_LT(lg, 40);
  EXPECT_GT(rg, 200);
  EXPECT_LT(rr, 40);
}

TEST_F(Renderer3DGpuTest, SvgCardAutoResolutionRedrawsOnlyWhenProjectedSizeChanges) {
  Renderer3D renderer(*device_);
  Scene3D scene;
  scene.camera.position = {0.0f, 1.5f, 8.0f};
  scene.camera.target = {0.0f, 1.0f, 0.0f};
  scene.light.castShadows = false;
  scene.fog.enabled = false;
  scene.outline.enabled = false;

  scene.cards.push_back(SvgCard{
      .svg = SvgSource{"auto-circle", kRedCircleSvg, 0},
      .basePosition = {0.0f, 0.0f, 0.0f},
      .width = 2.0f,
      .height = 2.0f,
      .castShadow = false,
  });

  const FrameSettings frame{160, 120, 1};
  ASSERT_TRUE(renderer.render(scene, frame).has_value());
  EXPECT_EQ(renderer.svgCache().stats().misses, 1u);
  EXPECT_EQ(renderer.svgCache().stats().hits, 0u);

  // Same camera distance -> same projected size -> cache hit, no redraw.
  ASSERT_TRUE(renderer.render(scene, frame).has_value());
  EXPECT_EQ(renderer.svgCache().stats().misses, 1u);
  EXPECT_EQ(renderer.svgCache().stats().hits, 1u);

  // Move camera much closer -> projected pixel size increases -> redraws at higher resolution.
  scene.camera.position = {0.0f, 1.5f, 3.0f};
  ASSERT_TRUE(renderer.render(scene, frame).has_value());
  EXPECT_EQ(renderer.svgCache().stats().misses, 2u);
}

TEST_F(Renderer3DGpuTest, SkyUsesFlatBandsAndShadowUsesTintedColorNotBlack) {
  Renderer3D renderer(*device_);
  Scene3D scene;
  scene.camera.position = {0, 2, 6};
  scene.camera.target = {0, 2.5f, 0};
  scene.sky.bands = 4;
  scene.sky.horizonColor = {0.9f, 0.95f, 1.0f};
  scene.sky.zenithColor = {0.3f, 0.5f, 0.9f};
  scene.sky.topElevation = 0.5f;
  scene.outline.enabled = false;

  // Empty sky render: count distinct colors along center column.
  auto skyImg = renderer.render(scene, FrameSettings{64, 128, 1});
  ASSERT_TRUE(skyImg.has_value());
  std::set<std::tuple<uint8_t, uint8_t, uint8_t>> skyColors;
  for (uint32_t y = 0; y < skyImg->height; ++y) {
    skyColors.insert(PixelAt(*skyImg, 32, y));
  }
  EXPECT_GE(skyColors.size(), 2u);
  EXPECT_LE(skyColors.size(), 4u);

  // Shadow face uses tinted blue shadowColor, not black.
  Scene3D boxScene;
  boxScene.camera.position = {0, 1.0f, 5.0f};
  boxScene.camera.target = {0, 1.0f, 0.0f};
  // Light points along +Z (away from camera), so the +Z face facing the camera is in self-shadow.
  boxScene.light.direction = {0.0f, -0.2f, 1.0f};
  boxScene.light.shadowColor = {0.40f, 0.55f, 0.90f};
  boxScene.light.castShadows = false;
  boxScene.rim.enabled = false;
  boxScene.fog.enabled = false;
  boxScene.outline.enabled = false;
  auto cube = Mesh::Create(MakeBox({2.0f, 2.0f, 2.0f}, {1, 1, 1, 1}, {1, 1, 1, 1}));
  boxScene.instances.push_back(MeshInstance{.mesh = cube.value()});

  auto boxImg = renderer.render(boxScene, FrameSettings{64, 64, 1});
  ASSERT_TRUE(boxImg.has_value());
  const auto [r, g, b] = PixelAt(*boxImg, 32, 32);
  EXPECT_GT(b, r + 60);
  EXPECT_GT(r, 80);
}

TEST_F(Renderer3DGpuTest, SvgCardRespectsDepthOcclusionAndDecalAppearsOnTile) {
  Renderer3D renderer(*device_);
  Scene3D scene;
  scene.camera.position = {0.0f, 2.2f, 6.5f};
  scene.camera.target = {0.0f, 1.0f, 0.0f};
  scene.light.castShadows = false;
  scene.fog.enabled = false;
  scene.outline.enabled = false;

  auto ground = Mesh::Create(
      MakeBox({10.0f, 0.4f, 10.0f}, {0.95f, 0.95f, 0.95f, 1.0f}, {0.8f, 0.8f, 0.8f, 1.0f}));
  scene.instances.push_back(MeshInstance{
      .mesh = ground.value(),
      .worldFromModel = Matrix4f::Translate({0, -0.4f, 0}),
      .receiveDecals = true,
  });

  // Red circle SVG card at z = 0.
  scene.cards.push_back(SvgCard{
      .svg = SvgSource{"red-circle", kRedCircleSvg, 0},
      .basePosition = {0.0f, 0.0f, 0.0f},
      .width = 2.0f,
      .height = 2.0f,
      .castShadow = false,
      .explicitWidthPx = 128,
      .explicitHeightPx = 128,
  });

  // Blue square SVG decal on the ground in front of the card.
  scene.decals.push_back(SvgDecal{
      .svg = SvgSource{"blue-decal", kBlueSquareSvg, 0},
      .position = {0.0f, 0.0f, 2.2f},
      .size = {1.8f, 1.8f},
      .lit = false,
      .receiveShadow = false,
      .explicitWidthPx = 128,
      .explicitHeightPx = 128,
  });

  const FrameSettings frame{160, 120, 1};
  auto unoccluded = renderer.render(scene, frame);
  ASSERT_TRUE(unoccluded.has_value());
  EXPECT_EQ(renderer.svgCache().stats().misses, 2u);

  // Center pixel should show the red SVG card.
  const auto [cr, cg, cb] = PixelAt(*unoccluded, 80, 60);
  EXPECT_GT(cr, 170);
  EXPECT_LT(cb, 100);

  // Lower-center pixel on the ground should show the blue SVG decal.
  const auto [dr, dg, db] = PixelAt(*unoccluded, 80, 104);
  EXPECT_GT(db, 170);
  EXPECT_LT(dr, 100);

  // Place a green box in front of the card (at z = 1.5) -> depth buffer occludes the card!
  auto wall = Mesh::Create(
      MakeBox({2.4f, 2.4f, 0.4f}, {0.15f, 0.85f, 0.25f, 1.0f}, {0.15f, 0.85f, 0.25f, 1.0f}));
  scene.instances.push_back(MeshInstance{
      .mesh = wall.value(),
      .worldFromModel = Matrix4f::Translate({0.0f, 0.0f, 1.5f}),
      .lit = false,
  });

  auto occluded = renderer.render(scene, frame);
  ASSERT_TRUE(occluded.has_value());
  // Neither SVG changed -> cache hits, zero extra SVG redraws!
  EXPECT_EQ(renderer.svgCache().stats().misses, 2u);
  EXPECT_EQ(renderer.svgCache().stats().hits, 2u);

  // Center pixel is now the green occluder box, NOT the red SVG card.
  const auto [wr, wg, wb] = PixelAt(*occluded, 80, 60);
  EXPECT_GT(wg, 180);
  EXPECT_LT(wr, 80);
}

TEST_F(Renderer3DGpuTest, DemoSceneLoadsAndRendersDeterministically) {
  const std::string scenePath =
      Runfiles::instance().Rlocation("donner/engine/render3d/demo/demo_scene.json");
  ASSERT_FALSE(scenePath.empty());
  auto loaded = LoadSceneJsonFile(scenePath);
  ASSERT_TRUE(loaded.has_value()) << loaded.error();

  // Render at half demo size for fast deterministic CI coverage.
  loaded->frame.width = 320;
  loaded->frame.height = 180;
  loaded->frame.samplesPerAxis = 2;

  Renderer3D renderer(*device_);
  auto first = renderer.render(loaded->scene, loaded->frame);
  ASSERT_TRUE(first.has_value()) << first.error();
  EXPECT_GT(renderer.lastFrameStats().instancesDrawn, 20u);
  EXPECT_EQ(renderer.lastFrameStats().cardsDrawn, 1u);
  EXPECT_EQ(renderer.lastFrameStats().decalsDrawn, 2u);
  EXPECT_EQ(renderer.lastFrameStats().shadowMapSize, 2048u);

  auto second = renderer.render(loaded->scene, loaded->frame);
  ASSERT_TRUE(second.has_value()) << second.error();
  const svg_suite::ComparisonResult cmp =
      svg_suite::CompareImages(AsImageView(*first), AsImageView(*second));
  EXPECT_TRUE(cmp.passed) << cmp.error;
  EXPECT_EQ(cmp.mismatchedPixels, 0);
  // Second frame served all 3 SVGs (1 card + 2 decals) from cache without redrawing.
  EXPECT_EQ(renderer.svgCache().stats().misses, 3u);
  EXPECT_EQ(renderer.svgCache().stats().hits, 3u);

  // Compare against the committed golden PNG via Donner's shared pixelmatch comparator.
  const std::string goldenPath =
      Runfiles::instance().Rlocation("donner/engine/render3d/tests/testdata/demo_scene_golden.png");
  ASSERT_FALSE(goldenPath.empty());
  const svg_suite::ImageResult golden = svg_suite::ReadPng(goldenPath);
  ASSERT_TRUE(golden.image.has_value()) << golden.error;
  const svg_suite::ImageView goldenView{golden.image->width, golden.image->height,
                                        golden.image->strideInPixels, golden.image->data};
  svg_suite::ComparisonOptions opts;
  opts.threshold = 0.02;
  opts.maxMismatchedPixels = 20;
  opts.includeAntiAliasing = false;
  const svg_suite::ComparisonResult goldenCmp =
      svg_suite::CompareImages(goldenView, AsImageView(*first), opts);
  EXPECT_TRUE(goldenCmp.passed) << "Demo scene diverged from golden ("
                                << goldenCmp.mismatchedPixels.value_or(-1)
                                << " mismatched pixels): " << goldenCmp.error;
}

}  // namespace
}  // namespace donner::engine::render3d
