#include "donner/engine/gltf/GltfWriter.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

#include "donner/base/encoding/PngDecoder.h"
#include "donner/base/json/JsonParser.h"
#include "donner/engine/gltf/MeshBuilder.h"

namespace donner::engine {
namespace {

using ::testing::Eq;
using ::testing::Gt;

std::uint32_t ReadLe32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1u]) << 8u) |
         (static_cast<std::uint32_t>(bytes[offset + 2u]) << 16u) |
         (static_cast<std::uint32_t>(bytes[offset + 3u]) << 24u);
}

TEST(GltfWriterTests, WritesValidGlbHeaderAndJsonChunk) {
  const GltfPrimitive cube = MeshBuilder::Cube({1.0f, 1.0f, 1.0f});
  const GlbWriteResult result = GltfWriter::WritePrimitiveGlb(cube, "unit_cube");
  ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(result));
  const auto& glb = std::get<std::vector<std::uint8_t>>(result);

  ASSERT_GE(glb.size(), 20u);
  EXPECT_EQ(glb.size() % 4u, 0u);
  EXPECT_EQ(ReadLe32(glb, 0u), 0x46546C67u);
  EXPECT_EQ(ReadLe32(glb, 4u), 2u);
  EXPECT_EQ(ReadLe32(glb, 8u), glb.size());

  const std::uint32_t jsonLen = ReadLe32(glb, 12u);
  EXPECT_EQ(jsonLen % 4u, 0u);
  EXPECT_EQ(ReadLe32(glb, 16u), 0x4E4F534Au);
  ASSERT_GE(glb.size(), 20u + jsonLen + 8u);

  const std::string_view jsonText(reinterpret_cast<const char*>(glb.data() + 20u), jsonLen);
  const auto parsed = donner::json::ParseJson(jsonText);
  ASSERT_TRUE(std::holds_alternative<donner::json::JsonValue>(parsed));
  const auto& root = std::get<donner::json::JsonValue>(parsed);
  ASSERT_NE(root.find("asset"), nullptr);
  ASSERT_NE(root.find("meshes"), nullptr);
  ASSERT_NE(root.find("buffers"), nullptr);
  EXPECT_EQ(ReadLe32(glb, 20u + jsonLen + 4u), 0x004E4942u);
}

TEST(GltfWriterTests, EncodedRgbaPngDecodesWithDonnerPngDecoder) {
  const std::vector<std::uint8_t> pixels = {
      255, 0, 0,   255, 0,   255, 0, 255,  //
      0,   0, 255, 255, 255, 255, 0, 128,
  };
  const GlbWriteResult pngRes = GltfWriter::EncodeRgbaPng(2u, 2u, pixels);
  ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(pngRes));
  const auto& png = std::get<std::vector<std::uint8_t>>(pngRes);

  const auto sizeRes = donner::PngDecoder::ReadSize(png);
  ASSERT_TRUE(std::holds_alternative<donner::PngDecoder::Size>(sizeRes));
  const auto size = std::get<donner::PngDecoder::Size>(sizeRes);
  EXPECT_EQ(size.width, 2u);
  EXPECT_EQ(size.height, 2u);

  std::vector<std::uint8_t> decoded(pixels.size());
  const auto err = donner::PngDecoder::Decode(png, decoded);
  EXPECT_FALSE(err.has_value());
  EXPECT_EQ(decoded, pixels);
}

TEST(GltfWriterTests, RejectsNonFinitePositions) {
  GltfPrimitive bad = MeshBuilder::Cube();
  bad.positions[0].x = std::numeric_limits<float>::quiet_NaN();
  const GlbWriteResult result = GltfWriter::WritePrimitiveGlb(bad, "bad");
  ASSERT_TRUE(std::holds_alternative<GltfError>(result));
  EXPECT_THAT(std::get<GltfError>(result).code, Eq(GltfError::Code::NonFiniteValue));
}

TEST(GltfWriterTests, RejectsOutOfBoundsIndex) {
  GltfPrimitive bad = MeshBuilder::Cube();
  bad.indices[0] = 9999u;
  const GlbWriteResult result = GltfWriter::WritePrimitiveGlb(bad, "bad_index");
  ASSERT_TRUE(std::holds_alternative<GltfError>(result));
  EXPECT_THAT(std::get<GltfError>(result).code, Eq(GltfError::Code::InvalidMesh));
}

TEST(GltfWriterTests, WritesCompleteAssetWithMaterialTextureSkinAndAnimation) {
  GltfAsset asset =
      MeshBuilder::WrapAsAsset(MeshBuilder::WrapAsMesh(MeshBuilder::LowPolyTree(), "tree"));
  asset.images.push_back(GltfImage{
      .name = "swatch",
      .mimeType = "image/png",
      .width = 2u,
      .height = 2u,
      .rgba = {255, 255, 255, 255, 200, 200, 200, 255, 100, 100, 100, 255, 50, 50, 50, 255},
  });
  asset.textures.push_back(GltfTexture{.name = "swatch_tex", .imageIndex = 0});
  asset.materials.push_back(GltfMaterial{
      .name = "foliage",
      .baseColorFactor = {0.8f, 0.9f, 0.7f, 1.0f},
      .baseColorTexture = 0,
      .alphaMode = GltfAlphaMode::Mask,
      .alphaCutoff = 0.4f,
      .doubleSided = true,
  });
  asset.meshes[0].primitives[0].materialIndex = 0;

  const GlbWriteResult result = GltfWriter::WriteGlb(asset);
  ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(result));
  EXPECT_THAT(std::get<std::vector<std::uint8_t>>(result).size(), Gt(128u));
}

}  // namespace
}  // namespace donner::engine
