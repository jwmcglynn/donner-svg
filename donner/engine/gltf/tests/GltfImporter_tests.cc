#include "donner/engine/gltf/GltfImporter.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/encoding/Base64.h"
#include "donner/engine/gltf/GltfWriter.h"
#include "donner/engine/gltf/MeshBuilder.h"

namespace donner::engine {
namespace {

using ::testing::Eq;
using ::testing::FloatNear;
using ::testing::SizeIs;

std::vector<std::uint8_t> StringToBytes(std::string_view text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

void AppendLe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
}

void AppendBe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

template <typename T>
void AppendRaw(std::vector<std::uint8_t>& out, const T& value) {
  const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(T));
}

std::vector<std::uint8_t> BuildJpegSegment(std::uint8_t marker,
                                           const std::vector<std::uint8_t>& params) {
  const std::size_t len = params.size() + 2u;
  std::vector<std::uint8_t> out = {0xFFu, marker, static_cast<std::uint8_t>(len >> 8u),
                                   static_cast<std::uint8_t>(len & 0xFFu)};
  out.insert(out.end(), params.begin(), params.end());
  return out;
}

std::vector<std::uint8_t> MakeMinimalGrayscaleJpeg(std::uint16_t width, std::uint16_t height) {
  std::vector<std::uint8_t> jpeg = {0xFFu, 0xD8u};
  std::vector<std::uint8_t> dqt(65u, 8u);
  dqt[0] = 0u;
  auto seg = BuildJpegSegment(0xDBu, dqt);
  jpeg.insert(jpeg.end(), seg.begin(), seg.end());

  std::vector<std::uint8_t> sof = {
      8u,
      static_cast<std::uint8_t>(height >> 8u),
      static_cast<std::uint8_t>(height & 0xFFu),
      static_cast<std::uint8_t>(width >> 8u),
      static_cast<std::uint8_t>(width & 0xFFu),
      1u,
      1u,
      0x11u,
      0u,
  };
  seg = BuildJpegSegment(0xC0u, sof);
  jpeg.insert(jpeg.end(), seg.begin(), seg.end());

  std::vector<std::uint8_t> dht = {0x00u, 1u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00u,
                                   0x10u, 1u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00u};
  seg = BuildJpegSegment(0xC4u, dht);
  jpeg.insert(jpeg.end(), seg.begin(), seg.end());

  std::vector<std::uint8_t> sos = {1u, 1u, 0u, 0u, 63u, 0u};
  seg = BuildJpegSegment(0xDAu, sos);
  jpeg.insert(jpeg.end(), seg.begin(), seg.end());

  jpeg.push_back(0x00u);
  jpeg.push_back(0xFFu);
  jpeg.push_back(0xD9u);
  return jpeg;
}

std::vector<std::uint8_t> BuildRawGlb(std::string_view json,
                                      const std::vector<std::uint8_t>& bin = {}) {
  std::string paddedJson(json);
  while ((paddedJson.size() & 3u) != 0u) {
    paddedJson.push_back(' ');
  }
  std::vector<std::uint8_t> paddedBin = bin;
  while ((paddedBin.size() & 3u) != 0u) {
    paddedBin.push_back(0u);
  }
  const std::uint32_t totalLen = static_cast<std::uint32_t>(
      12u + 8u + paddedJson.size() + (paddedBin.empty() ? 0u : 8u + paddedBin.size()));
  std::vector<std::uint8_t> out;
  AppendLe32(out, 0x46546C67u);
  AppendLe32(out, 2u);
  AppendLe32(out, totalLen);
  AppendLe32(out, static_cast<std::uint32_t>(paddedJson.size()));
  AppendLe32(out, 0x4E4F534Au);
  out.insert(out.end(), paddedJson.begin(), paddedJson.end());
  if (!paddedBin.empty()) {
    AppendLe32(out, static_cast<std::uint32_t>(paddedBin.size()));
    AppendLe32(out, 0x004E4942u);
    out.insert(out.end(), paddedBin.begin(), paddedBin.end());
  }
  return out;
}

TEST(GltfImporterTests, RoundTripsAllMeshBuilderShapesThroughWriter) {
  const std::vector<std::pair<std::string, GltfPrimitive>> shapes = {
      {"cube", MeshBuilder::Cube({2.0f, 1.5f, 3.0f}, {0.9f, 0.2f, 0.1f, 1.0f})},
      {"ramp", MeshBuilder::Ramp({2.0f, 1.0f, 2.0f}, {0.3f, 0.7f, 0.9f, 1.0f})},
      {"rounded_box", MeshBuilder::RoundedBox({1.5f, 1.5f, 1.5f}, 0.2f, 2u)},
      {"cylinder", MeshBuilder::Cylinder(0.4f, 0.3f, 1.8f, 10u)},
      {"cone", MeshBuilder::Cone(0.6f, 1.4f, 8u)},
      {"rock", MeshBuilder::LowPolyRock(0.8f, 123u, 1u)},
      {"tree", MeshBuilder::LowPolyTree(2.5f, 0.8f, 77u)},
  };

  for (const auto& [name, original] : shapes) {
    const GlbWriteResult glbRes = GltfWriter::WritePrimitiveGlb(original, name);
    ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(glbRes)) << name;
    const auto& glb = std::get<std::vector<std::uint8_t>>(glbRes);

    const GltfLoadResult loadRes = GltfImporter::LoadFromBytes(glb);
    ASSERT_TRUE(std::holds_alternative<GltfAsset>(loadRes))
        << name << ": " << std::get<GltfError>(loadRes);
    const GltfAsset& loaded = std::get<GltfAsset>(loadRes);

    ASSERT_THAT(loaded.meshes, SizeIs(1u));
    ASSERT_THAT(loaded.meshes[0].primitives, SizeIs(1u));
    const GltfPrimitive& prim = loaded.meshes[0].primitives[0];
    EXPECT_EQ(loaded.meshes[0].name, name);
    EXPECT_EQ(prim.positions, original.positions);
    EXPECT_EQ(prim.normals, original.normals);
    EXPECT_EQ(prim.uvs, original.uvs);
    EXPECT_EQ(prim.colors, original.colors);
    EXPECT_EQ(prim.indices, original.indices);
    EXPECT_EQ(prim.bounds, original.bounds);
    EXPECT_EQ(loaded.bounds, original.bounds);
  }
}

TEST(GltfImporterTests, RoundTripsFullSceneMaterialTextureSkinAndAnimation) {
  GltfAsset src;
  src.images.push_back(GltfImage{
      .name = "checker",
      .mimeType = "image/png",
      .width = 2u,
      .height = 2u,
      .rgba = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128},
  });
  src.samplers.push_back(GltfSampler{.name = "linear", .magFilter = 9729, .minFilter = 9729});
  src.textures.push_back(GltfTexture{.name = "checker_tex", .imageIndex = 0, .samplerIndex = 0});
  src.materials.push_back(GltfMaterial{
      .name = "toon_mat",
      .baseColorFactor = {0.9f, 0.8f, 0.7f, 0.5f},
      .baseColorTexture = 0,
      .metallicFactor = 0.0f,
      .roughnessFactor = 1.0f,
      .emissiveFactor = {0.1f, 0.2f, 0.3f},
      .alphaMode = GltfAlphaMode::Blend,
      .alphaCutoff = 0.35f,
      .doubleSided = true,
  });

  GltfPrimitive cube = MeshBuilder::Cube({1.0f, 1.0f, 1.0f});
  cube.materialIndex = 0;
  cube.joints.assign(cube.positions.size(), {0u, 1u, 0u, 0u});
  cube.weights.assign(cube.positions.size(), {0.75f, 0.25f, 0.0f, 0.0f});
  src.meshes.push_back(MeshBuilder::WrapAsMesh(std::move(cube), "skinned_cube", 0));

  GltfNode rootNode;
  rootNode.name = "root";
  rootNode.translation = {10.0f, 0.0f, 0.0f};
  rootNode.children = {1, 2};
  GltfNode childMesh;
  childMesh.name = "mesh_node";
  childMesh.meshIndex = 0;
  childMesh.skinIndex = 0;
  childMesh.translation = {0.0f, 5.0f, 0.0f};
  GltfNode boneNode;
  boneNode.name = "bone_1";
  boneNode.translation = {0.0f, 1.0f, 0.0f};
  src.nodes = {rootNode, childMesh, boneNode};
  src.scenes.push_back(GltfScene{.name = "main", .rootNodes = {0}});
  src.defaultScene = 0;

  Mat4f invBind = Mat4f::Identity();
  invBind.m[13] = -1.0f;
  src.skins.push_back(GltfSkin{
      .name = "armature",
      .skeletonRoot = 0,
      .joints = {0, 2},
      .inverseBindMatrices = {Mat4f::Identity(), invBind},
  });

  GltfAnimation anim;
  anim.name = "hop";
  anim.samplers.push_back(GltfAnimationSampler{
      .interpolation = GltfAnimationInterpolation::Linear,
      .inputTimes = {0.0f, 0.5f, 1.0f},
      .outputValues = {0.0f, 5.0f, 0.0f, 0.0f, 7.0f, 0.0f, 0.0f, 5.0f, 0.0f},
      .outputComponents = 3u,
  });
  anim.channels.push_back(GltfAnimationChannel{
      .samplerIndex = 0,
      .targetNode = 1,
      .path = GltfAnimationPath::Translation,
  });
  src.animations.push_back(std::move(anim));

  const GlbWriteResult glbRes = GltfWriter::WriteGlb(src);
  ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(glbRes));
  const GltfLoadResult loadRes =
      GltfImporter::LoadFromBytes(std::get<std::vector<std::uint8_t>>(glbRes));
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(loadRes)) << std::get<GltfError>(loadRes);
  const GltfAsset& dst = std::get<GltfAsset>(loadRes);

  ASSERT_THAT(dst.images, SizeIs(1u));
  EXPECT_EQ(dst.images[0].width, 2u);
  EXPECT_EQ(dst.images[0].height, 2u);
  EXPECT_EQ(dst.images[0].rgba, src.images[0].rgba);
  ASSERT_THAT(dst.materials, SizeIs(1u));
  EXPECT_EQ(dst.materials[0].alphaMode, GltfAlphaMode::Blend);
  EXPECT_TRUE(dst.materials[0].doubleSided);
  EXPECT_EQ(dst.materials[0].baseColorTexture, 0);
  EXPECT_THAT(dst.materials[0].baseColorFactor.w, FloatNear(0.5f, 1e-5f));

  ASSERT_THAT(dst.nodes, SizeIs(3u));
  EXPECT_EQ(dst.nodes[1].parent, 0);
  EXPECT_THAT(dst.nodes[1].worldMatrix.m[12], FloatNear(10.0f, 1e-5f));
  EXPECT_THAT(dst.nodes[1].worldMatrix.m[13], FloatNear(5.0f, 1e-5f));
  EXPECT_THAT(dst.bounds.min.x, FloatNear(9.5f, 1e-4f));
  EXPECT_THAT(dst.bounds.max.y, FloatNear(5.5f, 1e-4f));

  ASSERT_THAT(dst.skins, SizeIs(1u));
  EXPECT_EQ(dst.skins[0].skeletonRoot, 0);
  EXPECT_EQ(dst.skins[0].joints, (std::vector<std::int32_t>{0, 2}));
  ASSERT_THAT(dst.skins[0].inverseBindMatrices, SizeIs(2u));
  EXPECT_THAT(dst.skins[0].inverseBindMatrices[1].m[13], FloatNear(-1.0f, 1e-5f));

  ASSERT_THAT(dst.animations, SizeIs(1u));
  EXPECT_EQ(dst.animations[0].name, "hop");
  EXPECT_THAT(dst.animations[0].durationSeconds, FloatNear(1.0f, 1e-5f));
  ASSERT_THAT(dst.animations[0].samplers, SizeIs(1u));
  EXPECT_EQ(dst.animations[0].samplers[0].outputComponents, 3u);
  EXPECT_EQ(dst.animations[0].channels[0].targetNode, 1);
}

TEST(GltfImporterTests, DecodesEmbeddedJpegInGlbAndDataUri) {
  const std::vector<std::uint8_t> jpeg = MakeMinimalGrayscaleJpeg(2u, 2u);
  GltfAsset src = MeshBuilder::WrapAsAsset(MeshBuilder::WrapAsMesh(MeshBuilder::Cube(), "box"));
  src.images.push_back(
      GltfImage{.name = "jpg_tex", .mimeType = "image/jpeg", .encodedBytes = jpeg});
  src.textures.push_back(GltfTexture{.imageIndex = 0});

  const GlbWriteResult glbRes = GltfWriter::WriteGlb(src);
  ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(glbRes));
  const GltfLoadResult loadRes =
      GltfImporter::LoadFromBytes(std::get<std::vector<std::uint8_t>>(glbRes));
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(loadRes)) << std::get<GltfError>(loadRes);
  const GltfAsset& loaded = std::get<GltfAsset>(loadRes);
  ASSERT_THAT(loaded.images, SizeIs(1u));
  EXPECT_EQ(loaded.images[0].mimeType, "image/jpeg");
  EXPECT_EQ(loaded.images[0].width, 2u);
  EXPECT_EQ(loaded.images[0].height, 2u);
  EXPECT_THAT(loaded.images[0].rgba, SizeIs(16u));
  EXPECT_EQ(loaded.images[0].rgba[0], 128u);
  EXPECT_EQ(loaded.images[0].rgba[3], 255u);

  const std::string dataUri = "data:image/jpeg;base64," + donner::EncodeBase64Data(jpeg);
  const std::string json = R"({"asset":{"version":"2.0"},"images":[{"uri":")" + dataUri + R"("}]})";
  const GltfLoadResult jsonRes = GltfImporter::LoadFromBytes(StringToBytes(json));
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(jsonRes)) << std::get<GltfError>(jsonRes);
  EXPECT_EQ(std::get<GltfAsset>(jsonRes).images[0].width, 2u);
}

TEST(GltfImporterTests, ComputesMissingNormalsForUnindexedTriangles) {
  std::vector<std::uint8_t> bin;
  const float verts[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  for (const float f : verts) {
    AppendRaw(bin, f);
  }
  const std::string json = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":36}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]
  })";
  const auto glb = BuildRawGlb(json, bin);

  const GltfLoadResult loadedRes = GltfImporter::LoadFromBytes(glb);
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(loadedRes)) << std::get<GltfError>(loadedRes);
  const GltfPrimitive& prim = std::get<GltfAsset>(loadedRes).meshes[0].primitives[0];
  ASSERT_THAT(prim.normals, SizeIs(3u));
  for (const Vec3f& n : prim.normals) {
    EXPECT_THAT(n.x, FloatNear(0.0f, 1e-5f));
    EXPECT_THAT(n.y, FloatNear(0.0f, 1e-5f));
    EXPECT_THAT(n.z, FloatNear(1.0f, 1e-5f));
  }
  EXPECT_EQ(prim.indices, (std::vector<std::uint32_t>{0u, 1u, 2u}));

  GltfLoadOptions noNormals;
  noNormals.computeMissingNormals = false;
  const GltfLoadResult noNormRes = GltfImporter::LoadFromBytes(glb, noNormals);
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(noNormRes));
  EXPECT_TRUE(std::get<GltfAsset>(noNormRes).meshes[0].primitives[0].normals.empty());
}

TEST(GltfImporterTests, SupportsSparseAccessorsWithAndWithoutBaseBufferView) {
  std::vector<std::uint8_t> bin;
  const float basePos[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  for (const float f : basePos) {
    AppendRaw(bin, f);
  }
  const std::uint16_t sparseIndices[2] = {0u, 2u};
  AppendRaw(bin, sparseIndices[0]);
  AppendRaw(bin, sparseIndices[1]);
  const float sparseValues[6] = {0.0f, 0.0f, 5.0f, 0.0f, 2.0f, 5.0f};
  for (const float f : sparseValues) {
    AppendRaw(bin, f);
  }

  const std::string withBaseJson = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":64}],
    "bufferViews":[
      {"buffer":0,"byteOffset":0,"byteLength":36},
      {"buffer":0,"byteOffset":36,"byteLength":4},
      {"buffer":0,"byteOffset":40,"byteLength":24}
    ],
    "accessors":[{
      "bufferView":0,"componentType":5126,"count":3,"type":"VEC3",
      "sparse":{
        "count":2,
        "indices":{"bufferView":1,"componentType":5123},
        "values":{"bufferView":2}
      }
    }],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]
  })";
  const auto resWithBase = GltfImporter::LoadFromBytes(BuildRawGlb(withBaseJson, bin));
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(resWithBase)) << std::get<GltfError>(resWithBase);
  const auto& posA = std::get<GltfAsset>(resWithBase).meshes[0].primitives[0].positions;
  EXPECT_EQ(posA[0], (Vec3f{0.0f, 0.0f, 5.0f}));
  EXPECT_EQ(posA[1], (Vec3f{1.0f, 0.0f, 0.0f}));
  EXPECT_EQ(posA[2], (Vec3f{0.0f, 2.0f, 5.0f}));

  const std::string zeroBaseJson = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":64}],
    "bufferViews":[
      {"buffer":0,"byteOffset":36,"byteLength":4},
      {"buffer":0,"byteOffset":40,"byteLength":24}
    ],
    "accessors":[{
      "componentType":5126,"count":3,"type":"VEC3",
      "sparse":{
        "count":2,
        "indices":{"bufferView":0,"componentType":5123},
        "values":{"bufferView":1}
      }
    }],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]
  })";
  const auto resZeroBase = GltfImporter::LoadFromBytes(BuildRawGlb(zeroBaseJson, bin));
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(resZeroBase)) << std::get<GltfError>(resZeroBase);
  const auto& posB = std::get<GltfAsset>(resZeroBase).meshes[0].primitives[0].positions;
  EXPECT_EQ(posB[0], (Vec3f{0.0f, 0.0f, 5.0f}));
  EXPECT_EQ(posB[1], (Vec3f{0.0f, 0.0f, 0.0f}));
  EXPECT_EQ(posB[2], (Vec3f{0.0f, 2.0f, 5.0f}));
}

TEST(GltfImporterTests, SupportsInterleavedStridedViewsAndNormalizedColorsAndStripTopology) {
  std::vector<std::uint8_t> bin;
  struct Vertex {
    float x, y, z;
    std::uint8_t r, g, b, pad;
  };
  const Vertex verts[4] = {
      {0.0f, 0.0f, 0.0f, 255u, 0u, 0u, 0u},
      {1.0f, 0.0f, 0.0f, 0u, 255u, 0u, 0u},
      {0.0f, 1.0f, 0.0f, 0u, 0u, 255u, 0u},
      {1.0f, 1.0f, 0.0f, 255u, 255u, 255u, 0u},
  };
  for (const Vertex& v : verts) {
    AppendRaw(bin, v);
  }
  const std::string json = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":64}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":64,"byteStride":16}],
    "accessors":[
      {"bufferView":0,"byteOffset":0,"componentType":5126,"count":4,"type":"VEC3"},
      {"bufferView":0,"byteOffset":12,"componentType":5121,"normalized":true,"count":4,"type":"VEC3"}
    ],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0,"COLOR_0":1},"mode":5}]}]
  })";
  const auto res = GltfImporter::LoadFromBytes(BuildRawGlb(json, bin));
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(res)) << std::get<GltfError>(res);
  const GltfPrimitive& prim = std::get<GltfAsset>(res).meshes[0].primitives[0];
  EXPECT_EQ(prim.indices, (std::vector<std::uint32_t>{0u, 1u, 2u, 2u, 1u, 3u}));
  ASSERT_THAT(prim.colors, SizeIs(4u));
  EXPECT_THAT(prim.colors[0].x, FloatNear(1.0f, 1e-5f));
  EXPECT_THAT(prim.colors[0].w, FloatNear(1.0f, 1e-5f));
  EXPECT_THAT(prim.colors[1].y, FloatNear(1.0f, 1e-5f));
}

TEST(GltfImporterTests, EnforcesExternalFilePolicyAndSandbox) {
  const std::filesystem::path dir =
      std::filesystem::path(::testing::TempDir()) / "donner_gltf_uri_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);

  std::vector<std::uint8_t> bin;
  const float verts[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  for (const float f : verts) {
    AppendRaw(bin, f);
  }
  {
    std::ofstream bf(dir / "mesh.bin", std::ios::binary);
    bf.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  }

  const std::string gltfText = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":36,"uri":"mesh.bin"}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]
  })";
  const std::filesystem::path gltfPath = dir / "scene.gltf";
  {
    std::ofstream gf(gltfPath, std::ios::binary);
    gf << gltfText;
  }

  const GltfLoadResult denied = GltfImporter::LoadFromFile(gltfPath);
  ASSERT_TRUE(std::holds_alternative<GltfError>(denied));
  EXPECT_THAT(std::get<GltfError>(denied).code, Eq(GltfError::Code::ExternalUriRefused));

  GltfLoadOptions allowedOpts;
  allowedOpts.allowExternalFiles = true;
  const GltfLoadResult ok = GltfImporter::LoadFromFile(gltfPath, allowedOpts);
  ASSERT_TRUE(std::holds_alternative<GltfAsset>(ok)) << std::get<GltfError>(ok);
  EXPECT_THAT(std::get<GltfAsset>(ok).meshes[0].primitives[0].positions, SizeIs(3u));

  const std::vector<std::string> forbiddenUris = {
      "http://example.com/mesh.bin",
      "https://example.com/mesh.bin",
      "file:///etc/passwd",
      "/etc/passwd",
      "../escape.bin",
      "%2e%2e/escape.bin",
      "sub\\\\mesh.bin",
  };
  for (const std::string& uri : forbiddenUris) {
    const std::string badJson =
        R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4,"uri":")" + uri + R"("}]})";
    GltfLoadOptions opts;
    opts.allowExternalFiles = true;
    opts.baseDirectory = dir;
    const GltfLoadResult res = GltfImporter::LoadFromBytes(StringToBytes(badJson), opts);
    ASSERT_TRUE(std::holds_alternative<GltfError>(res)) << uri;
    EXPECT_THAT(std::get<GltfError>(res).code, Eq(GltfError::Code::ExternalUriRefused)) << uri;
  }

#ifndef _WIN32
  const std::filesystem::path outsideFile =
      std::filesystem::path(::testing::TempDir()) / "donner_gltf_outside.bin";
  {
    std::ofstream out(outsideFile, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  }
  std::error_code symEc;
  std::filesystem::create_symlink(outsideFile, dir / "escape_link.bin", symEc);
  if (!symEc) {
    const std::string symJson =
        R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":36,"uri":"escape_link.bin"}]})";
    GltfLoadOptions symOpts;
    symOpts.allowExternalFiles = true;
    symOpts.baseDirectory = dir;
    const GltfLoadResult symRes = GltfImporter::LoadFromBytes(StringToBytes(symJson), symOpts);
    ASSERT_TRUE(std::holds_alternative<GltfError>(symRes));
    EXPECT_THAT(std::get<GltfError>(symRes).code, Eq(GltfError::Code::ExternalUriRefused));
  }
  std::filesystem::remove(outsideFile);
#endif

  std::filesystem::remove_all(dir);
}

TEST(GltfImporterTests, RejectsBrokenGlbContainersAndInvalidMetadata) {
  EXPECT_TRUE(std::holds_alternative<GltfError>(GltfImporter::LoadFromBytes({})));

  const std::vector<std::uint8_t> shortGlb = {'g', 'l', 'T', 'F', 2, 0, 0, 0};
  const auto shortRes = GltfImporter::LoadFromBytes(shortGlb);
  ASSERT_TRUE(std::holds_alternative<GltfError>(shortRes));
  EXPECT_EQ(std::get<GltfError>(shortRes).code, GltfError::Code::InvalidGlbHeader);

  std::vector<std::uint8_t> badVersion = BuildRawGlb(R"({"asset":{"version":"2.0"}})");
  badVersion[4] = 1u;
  const auto verRes = GltfImporter::LoadFromBytes(badVersion);
  ASSERT_TRUE(std::holds_alternative<GltfError>(verRes));
  EXPECT_EQ(std::get<GltfError>(verRes).code, GltfError::Code::UnsupportedVersion);

  std::vector<std::uint8_t> badLength = BuildRawGlb(R"({"asset":{"version":"2.0"}})");
  badLength[8] = 0xFFu;
  const auto lenRes = GltfImporter::LoadFromBytes(badLength);
  ASSERT_TRUE(std::holds_alternative<GltfError>(lenRes));
  EXPECT_EQ(std::get<GltfError>(lenRes).code, GltfError::Code::InvalidGlbHeader);

  const auto v1Json = GltfImporter::LoadFromBytes(StringToBytes(R"({"asset":{"version":"1.0"}})"));
  ASSERT_TRUE(std::holds_alternative<GltfError>(v1Json));
  EXPECT_EQ(std::get<GltfError>(v1Json).code, GltfError::Code::UnsupportedVersion);

  const auto reqExt = GltfImporter::LoadFromBytes(StringToBytes(
      R"({"asset":{"version":"2.0"},"extensionsRequired":["KHR_draco_mesh_compression"]})"));
  ASSERT_TRUE(std::holds_alternative<GltfError>(reqExt));
  EXPECT_EQ(std::get<GltfError>(reqExt).code, GltfError::Code::UnsupportedExtension);
}

TEST(GltfImporterTests, RejectsBufferViewAndAccessorOverflowAndInvalidSparse) {
  const std::vector<std::uint8_t> bin(16u, 0u);
  const std::string bvOverflow = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":16}],
    "bufferViews":[{"buffer":0,"byteOffset":18446744073709551610,"byteLength":16}]
  })";
  const auto bvRes = GltfImporter::LoadFromBytes(BuildRawGlb(bvOverflow, bin));
  ASSERT_TRUE(std::holds_alternative<GltfError>(bvRes));
  EXPECT_EQ(std::get<GltfError>(bvRes).code, GltfError::Code::InvalidBufferView);

  const std::string accOverflow = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":16}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":16}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":10,"type":"VEC3"}]
  })";
  const auto accRes = GltfImporter::LoadFromBytes(BuildRawGlb(accOverflow, bin));
  ASSERT_TRUE(std::holds_alternative<GltfError>(accRes));
  EXPECT_EQ(std::get<GltfError>(accRes).code, GltfError::Code::InvalidAccessor);

  const std::string badStride = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":16}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":16,"byteStride":8}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":1,"type":"VEC3"}]
  })";
  const auto strideRes = GltfImporter::LoadFromBytes(BuildRawGlb(badStride, bin));
  ASSERT_TRUE(std::holds_alternative<GltfError>(strideRes));
  EXPECT_EQ(std::get<GltfError>(strideRes).code, GltfError::Code::InvalidAccessor);

  std::vector<std::uint8_t> sparseBin;
  AppendRaw(sparseBin, std::uint16_t{1u});
  AppendRaw(sparseBin, std::uint16_t{1u});
  for (int i = 0; i < 6; ++i) {
    AppendRaw(sparseBin, 0.0f);
  }
  const std::string nonMonotonicSparse = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":28}],
    "bufferViews":[
      {"buffer":0,"byteOffset":0,"byteLength":4},
      {"buffer":0,"byteOffset":4,"byteLength":24}
    ],
    "accessors":[{
      "componentType":5126,"count":3,"type":"VEC3",
      "sparse":{"count":2,"indices":{"bufferView":0,"componentType":5123},"values":{"bufferView":1}}
    }]
  })";
  const auto spRes = GltfImporter::LoadFromBytes(BuildRawGlb(nonMonotonicSparse, sparseBin));
  ASSERT_TRUE(std::holds_alternative<GltfError>(spRes));
  EXPECT_EQ(std::get<GltfError>(spRes).code, GltfError::Code::InvalidSparseAccessor);
}

TEST(GltfImporterTests, RejectsCyclicNodeGraphMultipleParentsAndOversizedPngHeader) {
  const std::string cycleJson = R"({
    "asset":{"version":"2.0"},
    "nodes":[{"children":[1]},{"children":[0]}]
  })";
  const auto cycRes = GltfImporter::LoadFromBytes(StringToBytes(cycleJson));
  ASSERT_TRUE(std::holds_alternative<GltfError>(cycRes));
  EXPECT_EQ(std::get<GltfError>(cycRes).code, GltfError::Code::CyclicNodeGraph);

  const std::string twoParentsJson = R"({
    "asset":{"version":"2.0"},
    "nodes":[{"children":[2]},{"children":[2]},{}]
  })";
  const auto parentRes = GltfImporter::LoadFromBytes(StringToBytes(twoParentsJson));
  ASSERT_TRUE(std::holds_alternative<GltfError>(parentRes));
  EXPECT_EQ(std::get<GltfError>(parentRes).code, GltfError::Code::InvalidNode);

  std::vector<std::uint8_t> hugePng = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  AppendBe32(hugePng, 13u);
  hugePng.insert(hugePng.end(), {'I', 'H', 'D', 'R'});
  AppendBe32(hugePng, 16384u);
  AppendBe32(hugePng, 16384u);
  hugePng.insert(hugePng.end(), {8u, 6u, 0u, 0u, 0u, 0u, 0u, 0u, 0u});
  AppendBe32(hugePng, 0u);
  hugePng.insert(hugePng.end(), {'I', 'E', 'N', 'D', 0u, 0u, 0u, 0u});

  const std::string pngJson =
      R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":)" + std::to_string(hugePng.size()) +
      R"(}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":)" +
      std::to_string(hugePng.size()) + R"(}],"images":[{"bufferView":0,"mimeType":"image/png"}]})";
  const auto pngRes = GltfImporter::LoadFromBytes(BuildRawGlb(pngJson, hugePng));
  ASSERT_TRUE(std::holds_alternative<GltfError>(pngRes));
  EXPECT_EQ(std::get<GltfError>(pngRes).code, GltfError::Code::LimitExceeded);
}

TEST(GltfImporterTests, RejectsOutOfRangeIndexAndNaNPositions) {
  std::vector<std::uint8_t> bin;
  const float verts[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  for (const float f : verts) {
    AppendRaw(bin, f);
  }
  AppendRaw(bin, std::uint16_t{0u});
  AppendRaw(bin, std::uint16_t{1u});
  AppendRaw(bin, std::uint16_t{99u});
  const std::string badIdxJson = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":42}],
    "bufferViews":[
      {"buffer":0,"byteOffset":0,"byteLength":36},
      {"buffer":0,"byteOffset":36,"byteLength":6}
    ],
    "accessors":[
      {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
      {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}
    ],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}]
  })";
  const auto idxRes = GltfImporter::LoadFromBytes(BuildRawGlb(badIdxJson, bin));
  ASSERT_TRUE(std::holds_alternative<GltfError>(idxRes));
  EXPECT_EQ(std::get<GltfError>(idxRes).code, GltfError::Code::InvalidMesh);

  std::vector<std::uint8_t> nanBin;
  const float nanVerts[9] = {
      std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  for (const float f : nanVerts) {
    AppendRaw(nanBin, f);
  }
  const std::string nanJson = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":36}],
    "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]
  })";
  const auto nanRes = GltfImporter::LoadFromBytes(BuildRawGlb(nanJson, nanBin));
  ASSERT_TRUE(std::holds_alternative<GltfError>(nanRes));
  EXPECT_EQ(std::get<GltfError>(nanRes).code, GltfError::Code::NonFiniteValue);
}

}  // namespace
}  // namespace donner::engine
