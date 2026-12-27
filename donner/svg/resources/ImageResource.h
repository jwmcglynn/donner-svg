#pragma once
/// @file

#include <cstdint>
#include <memory>
#include <vector>

namespace donner::svg {

class ImageAnimation;

/// Largest width or height, in pixels, of a raster that Donner decodes or accepts from a host.
inline constexpr int kMaxImageDimension = 16384;

/// Contains a decoded image resource in RGBA format.
struct ImageResource {
  /// Pixel data in RGBA format.
  std::vector<uint8_t> data;

  /// Width of the image, in pixels.
  int width = 0;

  /// Height of the image, in pixels.
  int height = 0;

  /// Indexed frames when this raster is an animated GIF or WebP with several; null for static
  /// images and single-frame GIFs.
  std::shared_ptr<const ImageAnimation> animation;
};

}  // namespace donner::svg
