#include "donner/engine/render3d/Texture.h"

#include <algorithm>
#include <cmath>

namespace donner::engine::render3d {

Expected<std::shared_ptr<const Texture>, Render3DError> Texture::FromRgba(
    uint32_t width, uint32_t height, std::span<const uint8_t> rgba, bool premultiplied,
    const Render3DLimits& limits) {
  if (width == 0 || height == 0) {
    return MakeError(Render3DErrorCode::InvalidArgument, "texture has zero size");
  }
  if (width > limits.maxTextureDimension || height > limits.maxTextureDimension) {
    return MakeError(Render3DErrorCode::LimitExceeded, "texture is too large");
  }
  const size_t byteCount = static_cast<size_t>(width) * height * 4;
  if (rgba.size() != byteCount) {
    return MakeError(Render3DErrorCode::InvalidArgument, "texture byte count does not match size");
  }
  auto texture = std::shared_ptr<Texture>(new Texture());
  texture->width_ = width;
  texture->height_ = height;
  texture->texels_.assign(rgba.begin(), rgba.end());
  if (!premultiplied) {
    std::vector<uint8_t>& t = texture->texels_;
    for (size_t i = 0; i < byteCount; i += 4) {
      const uint32_t a = t[i + 3];
      for (int c = 0; c < 3; ++c) {
        t[i + c] = static_cast<uint8_t>((t[i + c] * a + 127) / 255);
      }
    }
  }
  return std::shared_ptr<const Texture>(std::move(texture));
}

Vector4f Texture::sample(float u, float v, TextureWrap wrap) const {
  if (!std::isfinite(u) || !std::isfinite(v)) {
    return {};
  }
  if (wrap == TextureWrap::Repeat) {
    u -= std::floor(u);
    v -= std::floor(v);
  }
  const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(width_) - 0.5f;
  const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(height_) - 0.5f;
  const float x0f = std::floor(fx);
  const float y0f = std::floor(fy);
  const float tx = fx - x0f;
  const float ty = fy - y0f;
  const int maxX = static_cast<int>(width_) - 1;
  const int maxY = static_cast<int>(height_) - 1;
  auto wrapIndex = [wrap](int i, int maxIndex) {
    if (wrap == TextureWrap::Repeat) {
      const int n = maxIndex + 1;
      return ((i % n) + n) % n;
    }
    return std::clamp(i, 0, maxIndex);
  };
  const int x0 = wrapIndex(static_cast<int>(x0f), maxX);
  const int x1 = wrapIndex(static_cast<int>(x0f) + 1, maxX);
  const int y0 = wrapIndex(static_cast<int>(y0f), maxY);
  const int y1 = wrapIndex(static_cast<int>(y0f) + 1, maxY);
  auto texel = [this](int x, int y) {
    const uint8_t* p = &texels_[(static_cast<size_t>(y) * width_ + x) * 4];
    return Vector4f{p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, p[3] / 255.0f};
  };
  const Vector4f a = texel(x0, y0);
  const Vector4f b = texel(x1, y0);
  const Vector4f c = texel(x0, y1);
  const Vector4f d = texel(x1, y1);
  auto mix = [](const Vector4f& p, const Vector4f& q, float t) {
    return Vector4f{p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.z + (q.z - p.z) * t,
                    p.w + (q.w - p.w) * t};
  };
  return mix(mix(a, b, tx), mix(c, d, tx), ty);
}

}  // namespace donner::engine::render3d
