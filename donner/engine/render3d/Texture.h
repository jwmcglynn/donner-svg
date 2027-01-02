#pragma once
/// @file
/// RGBA images and sampled textures of \ref donner::engine::render3d.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "donner/engine/render3d/Mesh.h"

namespace donner::engine::render3d {

/// Tightly packed 8-bit RGBA image with straight (not premultiplied) alpha.
struct RgbaImage {
  uint32_t width = 0;           //!< Width in pixels.
  uint32_t height = 0;          //!< Height in pixels.
  std::vector<uint8_t> pixels;  //!< `width * height * 4` bytes, rows top to bottom.
};

/// How texture coordinates outside [0, 1] are treated.
enum class TextureWrap : uint8_t {
  Clamp,   //!< Clamp to the edge texel.
  Repeat,  //!< Tile the texture.
};

/// Immutable texture sampled with bilinear filtering. Texels are stored premultiplied.
class Texture {
public:
  /**
   * Builds a texture from tightly packed RGBA8 texels.
   *
   * @param width Width in texels.
   * @param height Height in texels.
   * @param rgba `width * height * 4` bytes.
   * @param premultiplied True if \p rgba is already premultiplied, false for straight alpha.
   * @param limits Limits to enforce.
   */
  static Expected<std::shared_ptr<const Texture>, Render3DError> FromRgba(
      uint32_t width, uint32_t height, std::span<const uint8_t> rgba, bool premultiplied,
      const Render3DLimits& limits = {});

  /// Width in texels.
  uint32_t width() const { return width_; }
  /// Height in texels.
  uint32_t height() const { return height_; }
  /// Premultiplied texels, `width * height * 4` bytes.
  const std::vector<uint8_t>& texels() const { return texels_; }

  /**
   * Bilinear sample at texture coordinate (\p u, \p v), v pointing down the image.
   *
   * @param u Horizontal coordinate, 0 at the left edge and 1 at the right edge.
   * @param v Vertical coordinate, 0 at the top edge and 1 at the bottom edge.
   * @param wrap Treatment of coordinates outside [0, 1].
   * @return Premultiplied RGBA in [0, 1].
   */
  Vector4f sample(float u, float v, TextureWrap wrap = TextureWrap::Clamp) const;

private:
  Texture() = default;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  std::vector<uint8_t> texels_;
};

}  // namespace donner::engine::render3d
