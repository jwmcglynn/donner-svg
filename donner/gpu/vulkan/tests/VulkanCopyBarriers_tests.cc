/// @file
/// Tests of the barriers around a texture-to-buffer copy, recorded through a fake Vulkan
/// entry-point table, so that they run on every platform without a Vulkan driver.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <span>
#include <type_traits>
#include <vector>

#include "donner/gpu/CommandEncoder.h"
#include "donner/gpu/GpuLimits.h"
#include "donner/gpu/tests/GpuTestUtils.h"
#include "donner/gpu/vulkan/VulkanDevice.h"
#include "donner/gpu/vulkan/VulkanLoader.h"

namespace donner::gpu::vulkan {
namespace {

using testing::NotNull;
using testing::SizeIs;

constexpr uint32_t kExtent = 4;
constexpr uint64_t kBytesPerPixel = 4;
/// Bytes from the first to the last byte that one copy of the test texture writes.
constexpr uint64_t kCopySpanBytes =
    uint64_t{kTexelRowPitchAlignment} * (kExtent - 1) + kExtent * kBytesPerPixel;
constexpr uint64_t kBufferBytes = 4096;

/// Stages at which a draw or a dispatch reads a buffer.
constexpr VkPipelineStageFlags kBufferReadStages =
    VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

/// One buffer barrier or one copy into a buffer, in the order of recording.
struct BufferCommand {
  enum class Kind { Barrier, Copy };

  Kind kind = Kind::Barrier;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceSize offset = 0;  //!< First byte of the barrier, or of the copy.
  VkDeviceSize size = 0;    //!< Length of the barrier, or `VK_WHOLE_SIZE`; zero for a copy.
  VkPipelineStageFlags srcStage = 0;
  VkPipelineStageFlags dstStage = 0;
  VkAccessFlags srcAccess = 0;
  VkAccessFlags dstAccess = 0;

  friend std::ostream& operator<<(std::ostream& os, const BufferCommand& command) {
    if (command.kind == Kind::Copy) {
      return os << "copy into the buffer at byte " << command.offset;
    }
    os << "barrier from byte " << command.offset << ", size ";
    if (command.size == VK_WHOLE_SIZE) {
      os << "to the end";
    } else {
      os << command.size;
    }
    return os << std::hex << ", stages 0x" << command.srcStage << " -> 0x" << command.dstStage
              << ", access 0x" << command.srcAccess << " -> 0x" << command.dstAccess << std::dec;
  }
};

/// Whether \p stages names every stage of \p needed.
bool CoversStages(VkPipelineStageFlags stages, VkPipelineStageFlags needed) {
  return (stages & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) != 0 || (stages & needed) == needed;
}

/// Whether \p barrier covers every byte that \p copy writes.
bool CoversCopy(const BufferCommand& barrier, const BufferCommand& copy) {
  return barrier.kind == BufferCommand::Kind::Barrier && barrier.buffer == copy.buffer &&
         barrier.offset <= copy.offset &&
         (barrier.size == VK_WHOLE_SIZE ||
          barrier.offset + barrier.size >= copy.offset + kCopySpanBytes);
}

/// Fake Vulkan entry points that accept everything and record buffer barriers and copies.
class FakeCopyVulkan {
public:
  FakeCopyVulkan() { active_ = this; }
  ~FakeCopyVulkan() { active_ = nullptr; }

  FakeCopyVulkan(const FakeCopyVulkan&) = delete;
  FakeCopyVulkan& operator=(const FakeCopyVulkan&) = delete;

  VulkanApi makeApi() const {
    VulkanApi api;
    api.vkDestroyInstance = [](VkInstance, const VkAllocationCallbacks*) {};
    api.vkDestroyDevice = [](VkDevice, const VkAllocationCallbacks*) {};
    api.vkDestroyCommandPool = [](VkDevice, VkCommandPool, const VkAllocationCallbacks*) {};
    api.vkDeviceWaitIdle = [](VkDevice) { return VK_SUCCESS; };

    api.vkCreateImage = [](VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*,
                           VkImage* image) { return Create(image); };
    api.vkDestroyImage = [](VkDevice, VkImage, const VkAllocationCallbacks*) {};
    api.vkGetImageMemoryRequirements = [](VkDevice, VkImage, VkMemoryRequirements* requirements) {
      *requirements = VkMemoryRequirements{kBufferBytes, 16, 1};
    };
    api.vkBindImageMemory = [](VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) {
      return VK_SUCCESS;
    };

    api.vkCreateBuffer = [](VkDevice, const VkBufferCreateInfo*, const VkAllocationCallbacks*,
                            VkBuffer* buffer) { return Create(buffer); };
    api.vkDestroyBuffer = [](VkDevice, VkBuffer, const VkAllocationCallbacks*) {};
    api.vkGetBufferMemoryRequirements = [](VkDevice, VkBuffer, VkMemoryRequirements* requirements) {
      *requirements = VkMemoryRequirements{kBufferBytes, 16, 1};
    };
    api.vkBindBufferMemory = [](VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) {
      return VK_SUCCESS;
    };

    api.vkAllocateMemory = [](VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*,
                              VkDeviceMemory* memory) { return Create(memory); };
    api.vkFreeMemory = [](VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) {};
    api.vkMapMemory = [](VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags,
                         void** data) {
      *data = active_->hostMemory_.data();
      return VK_SUCCESS;
    };

    api.vkAllocateCommandBuffers = [](VkDevice, const VkCommandBufferAllocateInfo* info,
                                      VkCommandBuffer* commandBuffers) {
      for (VkCommandBuffer& commandBuffer : std::span(commandBuffers, info->commandBufferCount)) {
        Create(&commandBuffer);
      }
      return VK_SUCCESS;
    };
    api.vkFreeCommandBuffers = [](VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer*) {};
    api.vkBeginCommandBuffer = [](VkCommandBuffer, const VkCommandBufferBeginInfo*) {
      return VK_SUCCESS;
    };
    api.vkEndCommandBuffer = [](VkCommandBuffer) { return VK_SUCCESS; };
    api.vkCmdPipelineBarrier = CmdPipelineBarrier;
    api.vkCmdCopyImageToBuffer = CmdCopyImageToBuffer;

    api.vkCreateFence = [](VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*,
                           VkFence* fence) { return Create(fence); };
    api.vkDestroyFence = [](VkDevice, VkFence, const VkAllocationCallbacks*) {};
    api.vkWaitForFences = [](VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) {
      return VK_SUCCESS;
    };
    api.vkGetFenceStatus = [](VkDevice, VkFence) { return VK_SUCCESS; };
    api.vkQueueSubmit = [](VkQueue, uint32_t, const VkSubmitInfo*, VkFence) { return VK_SUCCESS; };
    return api;
  }

  /// Buffer barriers and copies in the order of recording.
  std::vector<BufferCommand> commands;

private:
  static FakeCopyVulkan* active_;

  template <typename Handle>
  static VkResult Create(Handle* handle) {
    if constexpr (std::is_pointer_v<Handle>) {
      *handle = reinterpret_cast<Handle>(active_->nextHandle_++);
    } else {
      *handle = static_cast<Handle>(active_->nextHandle_++);
    }
    return VK_SUCCESS;
  }

  static void VKAPI_CALL CmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags srcStage,
                                            VkPipelineStageFlags dstStage, VkDependencyFlags,
                                            uint32_t, const VkMemoryBarrier*,
                                            uint32_t bufferBarrierCount,
                                            const VkBufferMemoryBarrier* bufferBarriers, uint32_t,
                                            const VkImageMemoryBarrier*) {
    for (const VkBufferMemoryBarrier& barrier : std::span(bufferBarriers, bufferBarrierCount)) {
      active_->commands.push_back(BufferCommand{.kind = BufferCommand::Kind::Barrier,
                                                .buffer = barrier.buffer,
                                                .offset = barrier.offset,
                                                .size = barrier.size,
                                                .srcStage = srcStage,
                                                .dstStage = dstStage,
                                                .srcAccess = barrier.srcAccessMask,
                                                .dstAccess = barrier.dstAccessMask});
    }
  }

  static void VKAPI_CALL CmdCopyImageToBuffer(VkCommandBuffer, VkImage, VkImageLayout,
                                              VkBuffer buffer, uint32_t regionCount,
                                              const VkBufferImageCopy* regions) {
    for (const VkBufferImageCopy& region : std::span(regions, regionCount)) {
      active_->commands.push_back(BufferCommand{
          .kind = BufferCommand::Kind::Copy, .buffer = buffer, .offset = region.bufferOffset});
    }
  }

  uintptr_t nextHandle_ = 100;
  std::vector<uint8_t> hostMemory_ = std::vector<uint8_t>(kBufferBytes);
};

FakeCopyVulkan* FakeCopyVulkan::active_ = nullptr;

/// Matches a command list that holds a copy at index \p copyIndex, where a barrier since the copy
/// before it makes that copy wait for every draw and dispatch that still reads the bytes.
MATCHER_P(CopyWaitsForEarlierReads, copyIndex, "") {
  const BufferCommand& copy = arg[copyIndex];
  for (size_t i = copyIndex; i > 0 && arg[i - 1].kind == BufferCommand::Kind::Barrier; --i) {
    const BufferCommand& barrier = arg[i - 1];
    if (CoversCopy(barrier, copy) && CoversStages(barrier.srcStage, kBufferReadStages) &&
        CoversStages(barrier.dstStage, VK_PIPELINE_STAGE_TRANSFER_BIT) &&
        (barrier.dstAccess & VK_ACCESS_TRANSFER_WRITE_BIT) != 0) {
      return true;
    }
  }
  *result_listener << "the " << copy
                   << " has no barrier before it that waits for the stages that read buffers";
  return false;
}

class VulkanCopyBarriersTest : public testing::Test {
protected:
  void SetUp() override {
    const VulkanApi api = vulkan_.makeApi();
    device_ = VulkanDevice::CreateForTeardownTest(&api, 1, 2, 3);
    ASSERT_THAT(device_, NotNull());
    texture_ = GetResultOrFail(device_->createTexture(TextureDescriptor{
        "source", Extent2d{kExtent, kExtent}, TextureFormat::RGBA8Unorm, TextureUsage::CopySrc}));
    buffer_ = GetResultOrFail(device_->createBuffer(
        BufferDescriptor{"destination", kBufferBytes, BufferUsage::Vertex | BufferUsage::CopyDst}));
  }

  /// Copies the texture into the buffer once at each of \p offsets, all in one submission.
  void submitCopies(const std::vector<uint64_t>& offsets) {
    const std::unique_ptr<CommandEncoder> encoder =
        GetResultOrFail(device_->createCommandEncoder());
    ASSERT_THAT(encoder, NotNull());
    for (const uint64_t offset : offsets) {
      ASSERT_THAT(encoder->copyTextureToBuffer(
                      TexelCopyTextureInfo{texture_}, buffer_,
                      TexelCopyBufferLayout{offset, kTexelRowPitchAlignment, kExtent},
                      Extent2d{kExtent, kExtent}),
                  IsOk());
    }
    ASSERT_THAT(device_->submit(GetResultOrFail(encoder->finish())), HasResult());
  }

  /// Positions of the copies in the recorded commands.
  std::vector<size_t> copyIndices() const {
    std::vector<size_t> indices;
    for (size_t i = 0; i < vulkan_.commands.size(); ++i) {
      if (vulkan_.commands[i].kind == BufferCommand::Kind::Copy) {
        indices.push_back(i);
      }
    }
    return indices;
  }

  FakeCopyVulkan vulkan_;
  std::unique_ptr<VulkanDevice> device_;
  Texture texture_;
  Buffer buffer_;
};

/// A draw submitted earlier can still read the buffer when the copy starts.
TEST_F(VulkanCopyBarriersTest, CopyWaitsForReadsOfAnEarlierSubmission) {
  ASSERT_NO_FATAL_FAILURE(submitCopies({512}));

  const std::vector<size_t> copies = copyIndices();
  ASSERT_THAT(copies, SizeIs(1));
  EXPECT_THAT(vulkan_.commands, CopyWaitsForEarlierReads(copies[0]));
}

/// The barrier after the first copy waits for that copy only, not for draws between the copies.
TEST_F(VulkanCopyBarriersTest, EachCopyOfOneSubmissionWaitsForEarlierReads) {
  ASSERT_NO_FATAL_FAILURE(submitCopies({0, 2048}));

  const std::vector<size_t> copies = copyIndices();
  ASSERT_THAT(copies, SizeIs(2));
  EXPECT_THAT(vulkan_.commands, CopyWaitsForEarlierReads(copies[0]));
  EXPECT_THAT(vulkan_.commands, CopyWaitsForEarlierReads(copies[1]));
}

/// Guard: later draws, dispatches and the host see the copied bytes.
TEST_F(VulkanCopyBarriersTest, LaterReadsSeeTheCopiedBytes) {
  ASSERT_NO_FATAL_FAILURE(submitCopies({512}));

  const std::vector<size_t> copies = copyIndices();
  ASSERT_THAT(copies, SizeIs(1));
  ASSERT_THAT(vulkan_.commands, SizeIs(copies[0] + 2)) << "one barrier must follow the copy";
  const BufferCommand& after = vulkan_.commands[copies[0] + 1];
  EXPECT_TRUE(CoversCopy(after, vulkan_.commands[copies[0]])) << after;
  EXPECT_TRUE(CoversStages(after.srcStage, VK_PIPELINE_STAGE_TRANSFER_BIT)) << after;
  EXPECT_TRUE(CoversStages(after.dstStage, kBufferReadStages)) << after;
  EXPECT_NE(after.dstStage & VK_PIPELINE_STAGE_HOST_BIT, 0u) << after;
  EXPECT_NE(after.srcAccess & VK_ACCESS_TRANSFER_WRITE_BIT, 0u) << after;
  EXPECT_NE(after.dstAccess & VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT, 0u) << after;
  EXPECT_NE(after.dstAccess & VK_ACCESS_HOST_READ_BIT, 0u) << after;
}

}  // namespace
}  // namespace donner::gpu::vulkan
