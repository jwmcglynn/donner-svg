#include "donner/engine/render3d/HeadlessDevice.h"

#if defined(__linux__)
#include "donner/gpu/vulkan/VulkanDevice.h"
#elif defined(__APPLE__)
#include "donner/gpu/metal/MetalDevice.h"
#endif

namespace donner::engine::render3d {

Expected<std::unique_ptr<gpu::Device>, Render3DError> CreateHeadlessDevice() {
#if defined(__linux__)
  std::unique_ptr<gpu::vulkan::VulkanDevice> device = gpu::vulkan::VulkanDevice::Create();
  if (!device) {
    return MakeError(Render3DErrorCode::IoError, "failed to create headless Vulkan 1.1 device");
  }
  return std::unique_ptr<gpu::Device>(std::move(device));
#elif defined(__APPLE__)
  std::unique_ptr<gpu::metal::MetalDevice> device = gpu::metal::MetalDevice::Create();
  if (!device) {
    return MakeError(Render3DErrorCode::IoError, "failed to create headless Metal device");
  }
  return std::unique_ptr<gpu::Device>(std::move(device));
#else
  return MakeError(Render3DErrorCode::InvalidArgument,
                   "no headless GPU backend is available on this platform");
#endif
}

}  // namespace donner::engine::render3d
