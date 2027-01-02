#pragma once
/// @file
/// \ref donner::engine::render3d::Renderer3D, a \c donner::gpu-backed 3D renderer for flat,
/// vector-illustration-style stages with SVG cards and decals.

#include <memory>

#include "donner/engine/render3d/Scene3D.h"
#include "donner/gpu/Device.h"

namespace donner::engine::render3d {

/**
 * Draws 3D scenes on a \ref donner::gpu::Device in a flat, drawn style: banded light with a
 * tinted shadow color, a hard-edged shadow map, stepped rim light, silhouette and crease lines
 * of even screen width, banded fog, a banded sky, SVG cards and decals rasterized by Donner,
 * and supersampled antialiasing.
 *
 * Works on every \c donner::gpu backend (Vulkan, Metal, browser WebGPU, and RecordingDevice)
 * with no window required.
 */
class Renderer3D {
public:
  /**
   * Creates a renderer over an externally owned \p device. \p device must outlive this renderer.
   *
   * @param device GPU device (Vulkan, Metal, browser, or recording).
   * @param limits Resource limits checked on every frame.
   */
  explicit Renderer3D(gpu::Device& device, const Render3DLimits& limits = {});
  /// Destructor.
  ~Renderer3D();
  /// Move constructor.
  Renderer3D(Renderer3D&&) noexcept;
  /// Move assignment.
  Renderer3D& operator=(Renderer3D&&) noexcept;
  Renderer3D(const Renderer3D&) = delete;
  Renderer3D& operator=(const Renderer3D&) = delete;

  /**
   * Draws \p scene into an RGBA8 image on the GPU and reads the pixels back. Refuses scenes and
   * frames with invalid values or counts above the limits before touching the device.
   *
   * @param scene Scene to draw.
   * @param frame Output size and sampling.
   * @return Opaque image of `frame.width x frame.height` pixels, or an error.
   */
  Expected<RgbaImage, Render3DError> render(const Scene3D& scene, const FrameSettings& frame);

  /// Counters of the last successful frame.
  const FrameStats& lastFrameStats() const;

  /// Cache of Donner-rendered SVG textures used for cards and decals.
  SvgTextureCache& svgCache();
  /// Const access to the SVG texture cache.
  const SvgTextureCache& svgCache() const;

  /// Limits this renderer enforces.
  const Render3DLimits& limits() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace donner::engine::render3d
