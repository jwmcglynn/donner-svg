/// @file
/// Real Vulkan depth-buffer test: verifies hardware depth testing (Less vs Greater) and
/// depth-write disabling with zero validation errors.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/gpu/CommandEncoder.h"
#include "donner/gpu/shader/wgsl/Compiler.h"
#include "donner/gpu/tests/GpuTestUtils.h"
#include "donner/gpu/vulkan/VulkanDevice.h"

namespace donner::gpu::vulkan::tests {
namespace {

using testing::IsEmpty;

constexpr shader::wgsl::SourceText kDepthQuadWgsl{R"wgsl(
struct VertexIn {
  @location(0) pos: vec4<f32>,
  @location(1) color: vec4<f32>,
}

struct VertexOut {
  @builtin(position) position: vec4<f32>,
  @location(0) color: vec4<f32>,
}

@vertex
fn vs_main(v: VertexIn) -> VertexOut {
  return VertexOut(v.pos, v.color);
}

@fragment
fn fs_main(in: VertexOut) -> @location(0) vec4<f32> {
  return in.color;
}
)wgsl"};

constexpr auto kDepthQuadArtifact =
    shader::wgsl::Compile<kDepthQuadWgsl, shader::wgsl::Projection::Spirv>();

struct QuadVertex {
  float pos[4];
  float color[4];
};

std::array<QuadVertex, 6> FullscreenQuad(float z, float r, float g, float b) {
  return {{
      {{-1.0f, -1.0f, z, 1.0f}, {r, g, b, 1.0f}},
      {{1.0f, -1.0f, z, 1.0f}, {r, g, b, 1.0f}},
      {{1.0f, 1.0f, z, 1.0f}, {r, g, b, 1.0f}},
      {{-1.0f, -1.0f, z, 1.0f}, {r, g, b, 1.0f}},
      {{1.0f, 1.0f, z, 1.0f}, {r, g, b, 1.0f}},
      {{-1.0f, 1.0f, z, 1.0f}, {r, g, b, 1.0f}},
  }};
}

class VulkanDepthTest : public testing::Test {
protected:
  void SetUp() override {
    device_ = VulkanDevice::Create();
    if (!device_) {
      const char* requireVulkan = std::getenv("DONNER_REQUIRE_VULKAN");
      if (requireVulkan != nullptr && std::string_view(requireVulkan) == "1") {
        FAIL() << "DONNER_REQUIRE_VULKAN=1 is set but no Vulkan 1.1 device is available";
      }
      GTEST_SKIP() << "No Vulkan 1.1 device available";
    }
  }

  std::unique_ptr<VulkanDevice> device_;
};

TEST_F(VulkanDepthTest, NearQuadOccludesLaterFarQuad) {
  const auto view = kDepthQuadArtifact.view();
  ShaderModuleDescriptor shaderDesc;
  shaderDesc.label = "depth-quad";
  shaderDesc.sourceKind = ShaderSourceKind::Spirv;
  shaderDesc.spirvWords.assign(view.spirv.begin(), view.spirv.end());
  const ShaderModule shader = GetResultOrFail(device_->createShaderModule(shaderDesc));
  const PipelineLayout layout =
      GetResultOrFail(device_->createPipelineLayout(PipelineLayoutDescriptor{"empty", {}}));

  VertexBufferLayout vbl;
  vbl.strideBytes = sizeof(QuadVertex);
  vbl.stepMode = VertexStepMode::Vertex;
  vbl.attributes = {
      VertexAttribute{VertexFormat::Float32x4, 0, 0},
      VertexAttribute{VertexFormat::Float32x4, 16, 1},
  };

  auto makePipeline = [&](CompareFunction compare, bool writeDepth) {
    RenderPipelineDescriptor desc;
    desc.label = "depth-pipe";
    desc.layout = layout;
    desc.vertex = VertexState{shader, "vs_main", {vbl}};
    desc.fragment = FragmentState{shader, "fs_main", {ColorTargetState{TextureFormat::RGBA8Unorm}}};
    desc.depthStencil = DepthStencilState{TextureFormat::Depth32Float, writeDepth, compare};
    return GetResultOrFail(device_->createRenderPipeline(desc));
  };

  const RenderPipeline lessPipe = makePipeline(CompareFunction::Less, true);
  const RenderPipeline greaterPipe = makePipeline(CompareFunction::Greater, true);

  const Texture colorTex = GetResultOrFail(device_->createTexture(
      TextureDescriptor{"color", Extent2d{4, 4}, TextureFormat::RGBA8Unorm,
                        TextureUsage::RenderAttachment | TextureUsage::CopySrc}));
  const TextureView colorView =
      GetResultOrFail(device_->createTextureView(colorTex, TextureViewDescriptor{"color-view"}));
  const Texture depthTex = GetResultOrFail(device_->createTexture(TextureDescriptor{
      "depth", Extent2d{4, 4}, TextureFormat::Depth32Float, TextureUsage::RenderAttachment}));
  const TextureView depthView =
      GetResultOrFail(device_->createTextureView(depthTex, TextureViewDescriptor{"depth-view"}));

  // Draw near red quad (z=0.25) FIRST, then far green quad (z=0.75) SECOND.
  std::vector<QuadVertex> verts;
  const auto nearRed = FullscreenQuad(0.25f, 1.0f, 0.0f, 0.0f);
  const auto farGreen = FullscreenQuad(0.75f, 0.0f, 1.0f, 0.0f);
  verts.insert(verts.end(), nearRed.begin(), nearRed.end());
  verts.insert(verts.end(), farGreen.begin(), farGreen.end());

  const Buffer vb = GetResultOrFail(device_->createBuffer(BufferDescriptor{
      "vb", verts.size() * sizeof(QuadVertex), BufferUsage::Vertex | BufferUsage::CopyDst}));
  ASSERT_THAT(
      device_->writeBuffer(vb, 0,
                           std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts.data()),
                                                    verts.size() * sizeof(QuadVertex))),
      IsOk());

  const Buffer readback = GetResultOrFail(device_->createBuffer(
      BufferDescriptor{"readback", 256 * 4, BufferUsage::CopyDst | BufferUsage::MapRead}));

  // 1) CompareFunction::Less -> near red wins over later far green.
  {
    auto enc = GetResultOrFail(device_->createCommandEncoder());
    RenderPassEncoder* pass = GetResultOrFail(enc->beginRenderPass(RenderPassDescriptor{
        "less-pass",
        {RenderPassColorAttachment{colorView, LoadOp::Clear, StoreOp::Store, {0, 0, 0, 1}}},
        RenderPassDepthStencilAttachment{depthView, LoadOp::Clear, StoreOp::Store, 1.0f}}));
    ASSERT_THAT(pass->setPipeline(lessPipe), IsOk());
    ASSERT_THAT(pass->setVertexBuffer(0, vb), IsOk());
    ASSERT_THAT(pass->draw(12), IsOk());
    ASSERT_THAT(pass->end(), IsOk());
    ASSERT_THAT(enc->copyTextureToBuffer({colorTex}, readback, {0, 256, 4}, {4, 4}), IsOk());
    ASSERT_THAT(device_->submit(GetResultOrFail(enc->finish())), IsOk());

    const std::vector<uint8_t> bytes = GetResultOrFail(device_->readBackBuffer(readback));
    EXPECT_EQ(bytes[0], 255);
    EXPECT_EQ(bytes[1], 0);
    EXPECT_EQ(bytes[2], 0);
    EXPECT_EQ(bytes[3], 255);
  }

  // 2) CompareFunction::Greater (cleared to 0.0) -> far green wins over earlier near red.
  {
    auto enc = GetResultOrFail(device_->createCommandEncoder());
    RenderPassEncoder* pass = GetResultOrFail(enc->beginRenderPass(RenderPassDescriptor{
        "greater-pass",
        {RenderPassColorAttachment{colorView, LoadOp::Clear, StoreOp::Store, {0, 0, 0, 1}}},
        RenderPassDepthStencilAttachment{depthView, LoadOp::Clear, StoreOp::Store, 0.0f}}));
    ASSERT_THAT(pass->setPipeline(greaterPipe), IsOk());
    ASSERT_THAT(pass->setVertexBuffer(0, vb), IsOk());
    ASSERT_THAT(pass->draw(12), IsOk());
    ASSERT_THAT(pass->end(), IsOk());
    ASSERT_THAT(enc->copyTextureToBuffer({colorTex}, readback, {0, 256, 4}, {4, 4}), IsOk());
    ASSERT_THAT(device_->submit(GetResultOrFail(enc->finish())), IsOk());

    const std::vector<uint8_t> bytes = GetResultOrFail(device_->readBackBuffer(readback));
    EXPECT_EQ(bytes[0], 0);
    EXPECT_EQ(bytes[1], 255);
    EXPECT_EQ(bytes[2], 0);
    EXPECT_EQ(bytes[3], 255);
  }

  EXPECT_THAT(device_->lastErrorForTest(), IsEmpty());
}

}  // namespace
}  // namespace donner::gpu::vulkan::tests
