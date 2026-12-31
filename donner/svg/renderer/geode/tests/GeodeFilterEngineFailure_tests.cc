/// @file
/// When the filter engine builds its programs, what happens when the runtime refuses them, also
/// when they combine mask layers, and an image whose texture the runtime refuses.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Vector2.h"
#include "donner/css/Color.h"
#include "donner/gpu/Device.h"
#include "donner/gpu/DeviceLost.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/filter/FilterGraph.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/RendererGeode.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/renderer/StrokeParams.h"
#include "donner/svg/renderer/geode/GeodeDevice.h"
#include "donner/svg/renderer/geode/GeodeFilterEngine.h"
#include "donner/svg/renderer/geode/GeodeNativeRoot.h"
#include "donner/svg/renderer/geode/GeodeRuntimeDeviceSource.h"

namespace donner::geode {
namespace {

/// What reached a \ref FakeComputeDevice, kept by the test because the context owns the device.
struct DeviceLog {
  size_t refusedComputePipelines = 0;
  /// Labels of the compute pipelines the device created, in order.
  std::vector<std::string> createdComputePipelines;
  /// Whether the device refuses the textures of images.
  bool refuseImageTextures = false;
  /// Whether the device refuses to write pixels to a texture.
  bool refuseTextureWrites = false;
  /// Command kinds of every submitted command buffer, in order.
  std::vector<std::vector<size_t>> submitted;
};

/// Whether a \ref FakeComputeDevice creates the compute pipelines it is asked for.
enum class ComputePipelines { Refused, Created };

/// Accepts every operation, except creating a compute pipeline when told to refuse it and what its
/// log refuses, and completes work at once.
class FakeComputeDevice final : public gpu::Device {
public:
  FakeComputeDevice(std::shared_ptr<DeviceLog> log, ComputePipelines computePipelines)
      : log_(std::move(log)), computePipelines_(computePipelines) {}

  gpu::ShaderSourceKind shaderSourceKind() const override { return gpu::ShaderSourceKind::Wgsl; }
  uint64_t completedSerial() const override { return lastSubmittedSerial(); }

protected:
  gpu::Status onCreateShaderModule(uint32_t, const gpu::ShaderModuleDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateBuffer(uint32_t, const gpu::BufferDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateTexture(uint32_t, const gpu::TextureDescriptor& descriptor) override {
    if (log_->refuseImageTextures && descriptor.label == "GeodeUploadedImage") {
      return gpu::GpuError{gpu::GpuErrorType::InvalidState, "injected image texture refusal"};
    }
    return gpu::OkStatus();
  }
  gpu::Status onCreateTextureView(uint32_t, uint32_t, const gpu::TextureViewDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateSampler(uint32_t, const gpu::SamplerDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateBindGroupLayout(uint32_t, const gpu::BindGroupLayoutDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateBindGroup(uint32_t, const gpu::BindGroupDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreatePipelineLayout(uint32_t, const gpu::PipelineLayoutDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateRenderPipeline(uint32_t, const gpu::RenderPipelineDescriptor&) override {
    return gpu::OkStatus();
  }
  gpu::Status onCreateComputePipeline(uint32_t,
                                      const gpu::ComputePipelineDescriptor& descriptor) override {
    if (computePipelines_ == ComputePipelines::Created) {
      log_->createdComputePipelines.emplace_back(std::string_view(descriptor.label));
      return gpu::OkStatus();
    }
    ++log_->refusedComputePipelines;
    return gpu::GpuError{gpu::GpuErrorType::InvalidState, "injected compute pipeline refusal"};
  }
  void onDestroyResource(std::string_view, uint32_t) override {}
  gpu::Status onWriteBuffer(uint32_t, uint64_t, std::span<const uint8_t>) override {
    return gpu::OkStatus();
  }
  gpu::Status onWriteTexture(uint32_t, std::span<const uint8_t>, const gpu::TexelCopyBufferLayout&,
                             const gpu::Extent2d&, const gpu::Origin2d&) override {
    if (log_->refuseTextureWrites) {
      return gpu::GpuError{gpu::GpuErrorType::InvalidState, "injected texture write refusal"};
    }
    return gpu::OkStatus();
  }
  gpu::Status onSubmit(uint64_t, std::span<const gpu::SubmittedCommandBuffer> buffers) override {
    for (const gpu::SubmittedCommandBuffer& buffer : buffers) {
      std::vector<size_t>& kinds = log_->submitted.emplace_back();
      for (const auto& command : buffer.commands) {
        kinds.push_back(command.index());
      }
    }
    return gpu::OkStatus();
  }

private:
  std::shared_ptr<DeviceLog> log_;
  ComputePipelines computePipelines_;
};

class FakeComputeSource final : public GeodeRuntimeDeviceSource {
public:
  FakeComputeSource(std::shared_ptr<DeviceLog> log, ComputePipelines computePipelines)
      : log_(std::move(log)), computePipelines_(computePipelines) {}

  std::unique_ptr<gpu::Device> openRuntimeDevice() override {
    return std::make_unique<FakeComputeDevice>(log_, computePipelines_);
  }

private:
  std::shared_ptr<DeviceLog> log_;
  ComputePipelines computePipelines_;
};

/// A Geode context over a \ref FakeComputeDevice that reports to \p log.
std::shared_ptr<GeodeDevice> CreateFakeComputeContext(std::shared_ptr<DeviceLog> log,
                                                      ComputePipelines computePipelines) {
  return GeodeDevice::CreateOverSelectedRoot(
      AdoptRuntimeDeviceSource(
          std::make_shared<FakeComputeSource>(std::move(log), computePipelines),
          GeodeGpuRootCapabilities{}, std::make_shared<gpu::DeviceLostState>()),
      gpu::TextureFormat::RGBA8Unorm);
}

enum class ProgramBuild { BeforeTheFrame, ByTheFirstFilter };

/// How a frame with one filter, a frame without one, and another frame with the filter ended.
struct Outcome {
  bool lostAfterFilterFrame = false;
  bool lostAfterPlainFrame = false;
  bool lostAfterSecondFilterFrame = false;
  uint64_t filterExecutions = 0;
  uint64_t secondFilterExecutions = 0;
  bool filterBudgetRejected = false;
  std::vector<std::vector<size_t>> submitted;

  bool operator==(const Outcome&) const = default;

  friend std::ostream& operator<<(std::ostream& os, const Outcome& outcome) {
    return os << "lost " << outcome.lostAfterFilterFrame << "/" << outcome.lostAfterPlainFrame
              << "/" << outcome.lostAfterSecondFilterFrame << ", executions "
              << outcome.filterExecutions << "/" << outcome.secondFilterExecutions << ", rejected "
              << outcome.filterBudgetRejected << ", submitted "
              << testing::PrintToString(outcome.submitted);
  }
};

/// The \ref Outcome of the frames, with how many programs the runtime had refused by then.
struct RefusedDrawing {
  Outcome outcome;
  size_t refusedAfterPlainFrame = 0;
  size_t refusedAfterSecondFilterFrame = 0;
};

RefusedDrawing DrawWithRefusedPrograms(ProgramBuild build) {
  RefusedDrawing drawing;
  Outcome& outcome = drawing.outcome;
  const auto log = std::make_shared<DeviceLog>();
  const std::shared_ptr<GeodeDevice> device =
      CreateFakeComputeContext(log, ComputePipelines::Refused);
  EXPECT_THAT(device, testing::NotNull());
  if (!device) {
    return drawing;
  }
  if (build == ProgramBuild::BeforeTheFrame) {
    device->filterEngine().buildAllPrograms();
  }

  svg::RendererGeode renderer(device);
  svg::RenderViewport viewport;
  viewport.size = Vector2d(64, 64);
  viewport.devicePixelRatio = 1.0;
  svg::PaintParams paint;
  paint.fill = svg::PaintServer::Solid{css::Color(css::RGBA(200, 40, 40, 255))};
  svg::components::FilterGraph graph;
  graph.nodes.push_back(
      svg::components::FilterNode{.primitive = svg::components::filter_primitive::GaussianBlur{
                                      .stdDeviationX = 3, .stdDeviationY = 3}});

  const auto drawFilterFrame = [&](bool programsRefused) {
    renderer.beginFrame(viewport);
    renderer.setPaint(paint);
    renderer.drawRect(Box2d({0, 0}, {8, 8}), svg::StrokeParams{});
    EXPECT_EQ(log->refusedComputePipelines != 0, programsRefused)
        << "Premise: whether the filter must ask for its programs inside the frame";
    renderer.pushFilterLayer(graph, Box2d({0, 0}, {64, 64}));
    renderer.setPaint(paint);
    renderer.drawRect(Box2d({16, 16}, {48, 48}), svg::StrokeParams{});
    renderer.popFilterLayer();
    EXPECT_NE(log->refusedComputePipelines, 0u);
    renderer.drawRect(Box2d({50, 50}, {60, 60}), svg::StrokeParams{});
    renderer.endFrame();
  };
  drawFilterFrame(build == ProgramBuild::BeforeTheFrame);
  outcome.lostAfterFilterFrame = renderer.deviceLost();
  outcome.filterExecutions = renderer.resourceStats().filterExecutions;
  outcome.filterBudgetRejected = renderer.resourceStats().filterBudgetRejected;

  renderer.beginFrame(viewport);
  renderer.setPaint(paint);
  renderer.drawRect(Box2d({16, 16}, {48, 48}), svg::StrokeParams{});
  renderer.endFrame();
  outcome.lostAfterPlainFrame = renderer.deviceLost();
  drawing.refusedAfterPlainFrame = log->refusedComputePipelines;

  drawFilterFrame(true);
  outcome.lostAfterSecondFilterFrame = renderer.deviceLost();
  outcome.secondFilterExecutions = renderer.resourceStats().filterExecutions;
  drawing.refusedAfterSecondFilterFrame = log->refusedComputePipelines;
  outcome.submitted = log->submitted;
  return drawing;
}

/// The runtime can refuse the filter programs in the middle of the frame that first needs them. The
/// frame must then end exactly as it does when they had been refused before it: the same commands
/// reach the queue, and the device's state is the same afterwards. A later filter does not ask the
/// runtime for the refused programs again.
TEST(GeodeFilterEngineFailure, RefusedProgramsEndTheFrameAlikeWheneverTheyAreBuilt) {
  const RefusedDrawing early = DrawWithRefusedPrograms(ProgramBuild::BeforeTheFrame);
  const RefusedDrawing midFrame = DrawWithRefusedPrograms(ProgramBuild::ByTheFirstFilter);

  EXPECT_THAT(early.outcome.submitted, testing::Not(testing::IsEmpty()));
  EXPECT_EQ(midFrame.outcome, early.outcome);
  EXPECT_THAT(midFrame.refusedAfterPlainFrame,
              testing::AllOf(testing::Gt(0u), testing::Lt(early.refusedAfterPlainFrame)))
      << "the filter must ask only for the programs it runs";
  EXPECT_EQ(midFrame.outcome.secondFilterExecutions, midFrame.outcome.filterExecutions)
      << "Premise: the second filter must get as far as the first";
  EXPECT_EQ(midFrame.refusedAfterSecondFilterFrame, midFrame.refusedAfterPlainFrame)
      << "the second filter must not build a program again";
}

/// A native compile of one program takes long enough to matter, so a filter compiles the programs
/// it runs and leaves the others alone, and drawing it again compiles nothing.
TEST(GeodeFilterEnginePrograms, AFilterBuildsOnlyTheProgramsItRuns) {
  const auto log = std::make_shared<DeviceLog>();
  const std::shared_ptr<GeodeDevice> device =
      CreateFakeComputeContext(log, ComputePipelines::Created);
  ASSERT_THAT(device, testing::NotNull());

  svg::RendererGeode renderer(device);
  svg::RenderViewport viewport;
  viewport.size = Vector2d(64, 64);
  viewport.devicePixelRatio = 1.0;
  svg::PaintParams paint;
  paint.fill = svg::PaintServer::Solid{css::Color(css::RGBA(200, 40, 40, 255))};
  svg::components::FilterGraph graph;
  graph.nodes.push_back(
      svg::components::FilterNode{.primitive = svg::components::filter_primitive::Flood{}});
  const auto drawFilterFrame = [&] {
    renderer.beginFrame(viewport);
    renderer.pushFilterLayer(graph, Box2d({0, 0}, {64, 64}));
    renderer.setPaint(paint);
    renderer.drawRect(Box2d({16, 16}, {48, 48}), svg::StrokeParams{});
    renderer.popFilterLayer();
    renderer.endFrame();
  };

  drawFilterFrame();
  ASSERT_THAT(renderer.resourceStats().filterExecutions, testing::Eq(1u));
  const std::vector<std::string> first = log->createdComputePipelines;
  EXPECT_THAT(first, testing::UnorderedElementsAre("Flood", "SubregionClip", "FilterResolve"));

  drawFilterFrame();
  EXPECT_THAT(log->createdComputePipelines, testing::ElementsAreArray(first));
}

/// A mask must know that it lost an image, so an image that the device cannot hold counts as
/// refused work of the frame.
TEST(GeodeFilterEngineFailure, RefusedImageUploadCountsAsRefusedWork) {
  svg::ImageResource image;
  image.data = {0, 0, 0, 255};
  image.width = 1;
  image.height = 1;
  struct Case {
    std::string_view label;
    bool refuseImageTextures;
    bool refuseTextureWrites;
    uint64_t refusals;
  };
  for (const Case& c : {Case{"accepted", false, false, 0}, Case{"texture refused", true, false, 1},
                        Case{"write refused", false, true, 1}}) {
    SCOPED_TRACE(c.label);
    const auto log = std::make_shared<DeviceLog>();
    const std::shared_ptr<GeodeDevice> device =
        CreateFakeComputeContext(log, ComputePipelines::Refused);
    ASSERT_THAT(device, testing::NotNull());
    svg::RendererGeode renderer(device);
    renderer.beginFrame(svg::RenderViewport{.size = Vector2d(64, 64), .devicePixelRatio = 1.0});
    log->refuseImageTextures = c.refuseImageTextures;
    log->refuseTextureWrites = c.refuseTextureWrites;
    renderer.drawImage(image, svg::ImageParams{.targetRect = Box2d({0, 0}, {64, 64})});
    EXPECT_THAT(renderer.cssMaskWorkBudget()->refusals, testing::Eq(c.refusals));
    renderer.endFrame();
  }
}

/// A mask operator that fails without a budget refusal stops the layers above it. They would
/// otherwise draw onto the mask that the failure cleared, and reveal content the stack hides.
TEST(GeodeFilterEngineFailure, FailedMaskCompositeStopsTheRemainingLayers) {
  constexpr std::uint64_t kExcludeLayers = 8;
  std::string images = "linear-gradient(white, white)";
  for (std::uint64_t i = 0; i < kExcludeLayers; ++i) {
    images += ", linear-gradient(white, white)";
  }
  const std::string source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)svg"
      R"svg(<rect width="64" height="64" fill="green" style="mask-composite: exclude; mask-image: )svg" +
      images + R"svg("/></svg>)svg";
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(source, warnings);
  ASSERT_FALSE(parsed.hasError()) << parsed.error();
  svg::SVGDocument document = std::move(parsed.result());

  const auto log = std::make_shared<DeviceLog>();
  const std::shared_ptr<GeodeDevice> device =
      CreateFakeComputeContext(log, ComputePipelines::Refused);
  ASSERT_THAT(device, testing::NotNull());
  svg::RendererGeode renderer(device);
  renderer.draw(document);

  ASSERT_THAT(log->refusedComputePipelines, testing::Gt(0u))
      << "Premise: the operator must need a program that the runtime refuses";
  ASSERT_FALSE(renderer.deviceLost()) << "Premise: the frame must go on after the failure";
  const svg::RendererResourceStats stats = renderer.resourceStats();
  ASSERT_FALSE(stats.filterBudgetRejected) << "Premise: no budget may stop the layers";
  ASSERT_THAT(stats.filterExecutions, testing::Ge(1u));

  ASSERT_THAT(renderer.cssMaskWorkBudget(), testing::NotNull());
  EXPECT_THAT(renderer.cssMaskWorkBudget()->refusals, testing::Gt(0u));
  EXPECT_THAT(stats.filterExecutions, testing::Lt(kExcludeLayers));
}

}  // namespace
}  // namespace donner::geode
