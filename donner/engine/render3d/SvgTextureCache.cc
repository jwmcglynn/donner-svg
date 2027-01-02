#include "donner/engine/render3d/SvgTextureCache.h"

#include <algorithm>
#include <sstream>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/SVG.h"
#include "donner/svg/renderer/Renderer.h"

namespace donner::engine::render3d {

namespace {

uint64_t HashBytesFnv1a(std::string_view text) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : text) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

}  // namespace

size_t SvgTextureCache::CacheKeyHash::operator()(const CacheKey& k) const noexcept {
  uint64_t h = k.contentHash;
  h ^= static_cast<uint64_t>(k.contentLength) * 0x9e3779b97f4a7c15ULL;
  h ^= k.revision * 0xbf58476d1ce4e5b9ULL;
  h ^= (static_cast<uint64_t>(k.width) << 32) | k.height;
  h ^= HashBytesFnv1a(k.key);
  return static_cast<size_t>(h ^ (h >> 33));
}

SvgTextureCache::SvgTextureCache(const Render3DLimits& limits) : limits_(limits) {}

Expected<std::shared_ptr<const Texture>, Render3DError> SvgTextureCache::getOrRender(
    const SvgSource& source, uint32_t widthPx, uint32_t heightPx) {
  if (source.svgContent.empty()) {
    return MakeError(Render3DErrorCode::InvalidArgument, "SVG source content is empty");
  }
  if (widthPx == 0 || heightPx == 0) {
    return MakeError(Render3DErrorCode::InvalidArgument, "SVG texture dimensions must be nonzero");
  }
  if (widthPx > limits_.maxTextureDimension || heightPx > limits_.maxTextureDimension) {
    return MakeError(Render3DErrorCode::LimitExceeded, "SVG texture dimensions exceed limit");
  }

  CacheKey cacheKey;
  cacheKey.contentHash = HashBytesFnv1a(source.svgContent);
  cacheKey.contentLength = source.svgContent.size();
  cacheKey.revision = source.revision;
  cacheKey.width = widthPx;
  cacheKey.height = heightPx;
  cacheKey.key = source.key;

  if (auto it = entries_.find(cacheKey);
      it != entries_.end() && it->second.svgContent == source.svgContent) {
    ++hits_;
    return it->second.texture;
  }

  const uint64_t newBytes = static_cast<uint64_t>(widthPx) * heightPx * 4u;
  if (entries_.size() >= limits_.maxSvgTextures) {
    return MakeError(Render3DErrorCode::LimitExceeded, "SVG texture cache entry limit exceeded");
  }
  if (newBytes > limits_.maxSvgTextureBytes ||
      totalBytes_ > limits_.maxSvgTextureBytes - newBytes) {
    return MakeError(Render3DErrorCode::LimitExceeded, "SVG texture cache byte limit exceeded");
  }

  svg::parser::SVGParser::Options options;
  ParseWarningSink warnings;
  auto parsed = svg::parser::SVGParser::ParseSVG(source.svgContent, warnings, options);
  if (parsed.hasError()) {
    std::ostringstream oss;
    oss << parsed.error();
    return MakeError(Render3DErrorCode::ParseError, "SVG parse failed: " + oss.str());
  }

  svg::SVGDocument document = std::move(parsed.result());
  svg::SVGSVGElement root = document.svgElement();
  if (!root.viewBox().has_value()) {
    const Vector2i intrinsic = document.canvasSize();
    if (intrinsic.x > 0 && intrinsic.y > 0) {
      root.setViewBox(Box2d::FromXYWH(0.0, 0.0, intrinsic.x, intrinsic.y));
    }
  }
  root.setWidth(Lengthd(static_cast<double>(widthPx), Lengthd::Unit::Px));
  root.setHeight(Lengthd(static_cast<double>(heightPx), Lengthd::Unit::Px));
  document.setCanvasSize(static_cast<int>(widthPx), static_cast<int>(heightPx));

  svg::Renderer renderer;
  renderer.draw(document);
  const svg::RendererBitmap bitmap = renderer.takeSnapshot();
  if (bitmap.empty() || static_cast<uint32_t>(bitmap.dimensions.x) != widthPx ||
      static_cast<uint32_t>(bitmap.dimensions.y) != heightPx) {
    return MakeError(Render3DErrorCode::InvalidArgument,
                     "Donner SVG renderer produced an empty or mismatched bitmap");
  }

  // Pack rows tightly if rowBytes includes alignment padding.
  const size_t tightRowBytes = static_cast<size_t>(widthPx) * 4u;
  std::vector<uint8_t> packed;
  std::span<const uint8_t> rgbaSpan;
  if (bitmap.rowBytes == tightRowBytes && bitmap.pixels.size() == tightRowBytes * heightPx) {
    rgbaSpan = bitmap.pixels;
  } else {
    packed.resize(tightRowBytes * heightPx);
    for (uint32_t y = 0; y < heightPx; ++y) {
      const size_t srcOffset = static_cast<size_t>(y) * bitmap.rowBytes;
      const size_t dstOffset = static_cast<size_t>(y) * tightRowBytes;
      std::copy_n(bitmap.pixels.data() + srcOffset, tightRowBytes, packed.data() + dstOffset);
    }
    rgbaSpan = packed;
  }

  const bool isPremultiplied = bitmap.alphaType == svg::AlphaType::Premultiplied;
  auto textureResult = Texture::FromRgba(widthPx, heightPx, rgbaSpan, isPremultiplied, limits_);
  if (!textureResult.has_value()) {
    return Unexpected(textureResult.error());
  }

  ++misses_;
  totalBytes_ += newBytes;
  Entry entry{source.svgContent, textureResult.value(), newBytes};
  entries_.insert_or_assign(std::move(cacheKey), std::move(entry));
  return textureResult.value();
}

void SvgTextureCache::clear() {
  entries_.clear();
  totalBytes_ = 0;
}

SvgCacheStats SvgTextureCache::stats() const {
  return SvgCacheStats{hits_, misses_, static_cast<uint32_t>(entries_.size()), totalBytes_};
}

}  // namespace donner::engine::render3d
