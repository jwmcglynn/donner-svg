#include "donner/engine/gltf/GltfLimits.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "donner/engine/gltf/GltfImporter.h"
#include "donner/engine/gltf/GltfWriter.h"
#include "donner/engine/gltf/MeshBuilder.h"

namespace donner::engine {
namespace {

using ::testing::Eq;

std::vector<std::uint8_t> ToBytes(std::string_view text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

void ExpectRejectedWithCode(std::span<const std::uint8_t> bytes, const GltfLoadOptions& opts,
                            GltfError::Code expectedCode, std::string_view label) {
  const GltfLoadResult res = GltfImporter::LoadFromBytes(bytes, opts);
  ASSERT_TRUE(std::holds_alternative<GltfError>(res)) << "Expected rejection for " << label;
  EXPECT_THAT(std::get<GltfError>(res).code, Eq(expectedCode)) << label;
}

GltfAsset BuildRichTestAsset() {
  GltfAsset asset;
  asset.images.push_back(GltfImage{
      .name = "tex0",
      .mimeType = "image/png",
      .width = 4u,
      .height = 4u,
      .rgba = std::vector<std::uint8_t>(64u, 200u),
  });
  asset.images.push_back(GltfImage{
      .name = "tex1",
      .mimeType = "image/png",
      .width = 4u,
      .height = 4u,
      .rgba = std::vector<std::uint8_t>(64u, 150u),
  });
  asset.samplers.push_back(GltfSampler{.name = "s0"});
  asset.samplers.push_back(GltfSampler{.name = "s1"});
  asset.textures.push_back(GltfTexture{.imageIndex = 0, .samplerIndex = 0});
  asset.textures.push_back(GltfTexture{.imageIndex = 1, .samplerIndex = 1});
  asset.materials.push_back(GltfMaterial{.name = "m0", .baseColorTexture = 0});
  asset.materials.push_back(GltfMaterial{.name = "m1", .baseColorTexture = 1});

  GltfMesh mesh0;
  mesh0.name = "mesh0";
  mesh0.primitives.push_back(MeshBuilder::Cube());
  mesh0.primitives.push_back(MeshBuilder::Ramp());
  mesh0.primitives[0].materialIndex = 0;
  mesh0.primitives[1].materialIndex = 1;
  asset.meshes.push_back(std::move(mesh0));
  asset.meshes.push_back(MeshBuilder::WrapAsMesh(MeshBuilder::Cone(), "mesh1", 0));

  GltfNode n0;
  n0.name = "n0";
  n0.children = {1};
  n0.meshIndex = 0;
  GltfNode n1;
  n1.name = "n1";
  n1.children = {2};
  n1.meshIndex = 1;
  GltfNode n2;
  n2.name = "n2";
  asset.nodes = {n0, n1, n2};

  asset.scenes.push_back(GltfScene{.name = "sc0", .rootNodes = {0}});
  asset.scenes.push_back(GltfScene{.name = "sc1", .rootNodes = {0}});
  asset.defaultScene = 0;

  asset.skins.push_back(GltfSkin{
      .name = "skin0",
      .joints = {0, 1, 2},
      .inverseBindMatrices = {Mat4f::Identity(), Mat4f::Identity(), Mat4f::Identity()},
  });
  asset.skins.push_back(GltfSkin{
      .name = "skin1",
      .joints = {0, 1},
  });

  GltfAnimation a0;
  a0.name = "a0";
  a0.samplers.push_back(GltfAnimationSampler{
      .inputTimes = {0.0f, 1.0f, 2.0f},
      .outputValues = {0, 0, 0, 1, 0, 0, 2, 0, 0},
      .outputComponents = 3u,
  });
  a0.samplers.push_back(GltfAnimationSampler{
      .inputTimes = {0.0f, 1.0f},
      .outputValues = {1, 1, 1, 2, 2, 2},
      .outputComponents = 3u,
  });
  a0.channels.push_back(GltfAnimationChannel{0, 0, GltfAnimationPath::Translation});
  a0.channels.push_back(GltfAnimationChannel{1, 1, GltfAnimationPath::Scale});

  GltfAnimation a1;
  a1.name = "a1";
  a1.samplers.push_back(GltfAnimationSampler{
      .inputTimes = {0.0f, 0.5f},
      .outputValues = {0, 0, 0, 1, 0, 0, 0, 1},
      .outputComponents = 4u,
  });
  a1.channels.push_back(GltfAnimationChannel{0, 2, GltfAnimationPath::Rotation});
  asset.animations = {std::move(a0), std::move(a1)};
  return asset;
}

TEST(GltfLimitsTests, EveryAssetLimitTriggersLimitExceeded) {
  const GltfAsset rich = BuildRichTestAsset();
  const GlbWriteResult glbRes = GltfWriter::WriteGlb(rich);
  ASSERT_TRUE(std::holds_alternative<std::vector<std::uint8_t>>(glbRes));
  const auto& glb = std::get<std::vector<std::uint8_t>>(glbRes);

  ASSERT_TRUE(std::holds_alternative<GltfAsset>(GltfImporter::LoadFromBytes(glb)));

  {
    GltfLoadOptions o;
    o.limits.maxInputBytes = glb.size() - 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::InputTooLarge, "maxInputBytes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxJsonBytes = 32u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxJsonBytes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxJsonDepth = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxJsonDepth");
  }
  {
    GltfLoadOptions o;
    o.limits.maxJsonNodes = 10u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxJsonNodes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxBuffers = 0u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxBuffers");
  }
  {
    GltfLoadOptions o;
    o.limits.maxBufferBytes = 16u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxBufferBytes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTotalBufferBytes = 16u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTotalBufferBytes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxBufferViews = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxBufferViews");
  }
  {
    GltfLoadOptions o;
    o.limits.maxAccessors = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxAccessors");
  }
  {
    GltfLoadOptions o;
    o.limits.maxMeshes = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxMeshes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxPrimitivesPerMesh = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxPrimitivesPerMesh");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTotalPrimitives = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTotalPrimitives");
  }
  {
    GltfLoadOptions o;
    o.limits.maxVerticesPerPrimitive = 10u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxVerticesPerPrimitive");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTotalVertices = 30u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTotalVertices");
  }
  {
    GltfLoadOptions o;
    o.limits.maxIndicesPerPrimitive = 12u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxIndicesPerPrimitive");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTotalIndices = 40u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTotalIndices");
  }
  {
    GltfLoadOptions o;
    o.limits.maxMaterials = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxMaterials");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTextures = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTextures");
  }
  {
    GltfLoadOptions o;
    o.limits.maxSamplers = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxSamplers");
  }
  {
    GltfLoadOptions o;
    o.limits.maxImages = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxImages");
  }
  {
    GltfLoadOptions o;
    o.limits.maxImageDimension = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxImageDimension");
  }
  {
    GltfLoadOptions o;
    o.limits.maxImageDecodedBytes = 32u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxImageDecodedBytes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTotalImageDecodedBytes = 96u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTotalImageDecodedBytes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxNodes = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxNodes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxNodeDepth = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxNodeDepth");
  }
  {
    GltfLoadOptions o;
    o.limits.maxScenes = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxScenes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxSkins = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxSkins");
  }
  {
    GltfLoadOptions o;
    o.limits.maxJointsPerSkin = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxJointsPerSkin");
  }
  {
    GltfLoadOptions o;
    o.limits.maxAnimations = 1u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxAnimations");
  }
  {
    GltfLoadOptions o;
    o.limits.maxAnimationSamplers = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxAnimationSamplers");
  }
  {
    GltfLoadOptions o;
    o.limits.maxAnimationChannels = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxAnimationChannels");
  }
  {
    GltfLoadOptions o;
    o.limits.maxAnimationKeyframes = 2u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxAnimationKeyframes");
  }
  {
    GltfLoadOptions o;
    o.limits.maxTotalAnimationKeyframes = 5u;
    ExpectRejectedWithCode(glb, o, GltfError::Code::LimitExceeded, "maxTotalAnimationKeyframes");
  }
}

TEST(GltfLimitsTests, EnforcesSparseCountAndUriLengthLimits) {
  const std::string sparseJson = R"({
    "asset":{"version":"2.0"},
    "buffers":[{"byteLength":32,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="}],
    "bufferViews":[
      {"buffer":0,"byteOffset":0,"byteLength":4},
      {"buffer":0,"byteOffset":4,"byteLength":24}
    ],
    "accessors":[{
      "componentType":5126,"count":4,"type":"VEC3",
      "sparse":{"count":2,"indices":{"bufferView":0,"componentType":5123},"values":{"bufferView":1}}
    }]
  })";
  GltfLoadOptions sparseOpts;
  sparseOpts.limits.maxSparseCount = 1u;
  ExpectRejectedWithCode(ToBytes(sparseJson), sparseOpts, GltfError::Code::LimitExceeded,
                         "maxSparseCount");

  const std::string longUriJson =
      R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4,"uri":"aaaaaaaaaaaaaaaaaaaa.bin"}]})";
  GltfLoadOptions uriOpts;
  uriOpts.limits.maxUriBytes = 8u;
  ExpectRejectedWithCode(ToBytes(longUriJson), uriOpts, GltfError::Code::ExternalUriRefused,
                         "maxUriBytes");
}

}  // namespace
}  // namespace donner::engine
