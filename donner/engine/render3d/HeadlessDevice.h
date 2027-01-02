#pragma once
/// @file
/// Creates a headless \ref donner::gpu::Device for offscreen 3D rendering without a window.

#include <memory>

#include "donner/engine/render3d/Mesh.h"
#include "donner/gpu/Device.h"

namespace donner::engine::render3d {

/// Creates a windowless GPU device for the current platform (Vulkan on Linux, Metal on macOS).
Expected<std::unique_ptr<gpu::Device>, Render3DError> CreateHeadlessDevice();

}  // namespace donner::engine::render3d
