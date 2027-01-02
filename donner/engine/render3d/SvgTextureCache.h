#pragma once
/// @file
/// Caches Donner-rendered SVG pictures as textures and redraws only when SVG content, revision,
/// or target pixel dimensions change.

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

#include "donner/engine/render3d/Mesh.h"
#include "donner/engine/render3d/Texture.h"

namespace donner::engine::render3d {

/// Identifies an SVG document and its caller-managed revision.
struct SvgSource {
  std::string key;         //!< Optional logical name or asset path.
  std::string svgContent;  //!< Raw UTF-8 SVG markup.
  uint64_t revision = 0;   //!< Bumped by caller when mutable content changes.
};

/// Cache statistics for diagnostics and tests.
struct SvgCacheStats {
  uint64_t hits = 0;        //!< Requests served without re-rendering.
  uint64_t misses = 0;      //!< Requests that parsed and rendered the SVG.
  uint32_t entryCount = 0;  //!< Entries currently held in cache.
  uint64_t totalBytes = 0;  //!< RGBA bytes held in cache.
};

/**
 * Renders SVG documents with Donner at requested pixel dimensions and caches the resulting
 * premultiplied \ref Texture. Redraws only when the SVG text, revision, key, or pixel size
 * changes. Enforces \ref Render3DLimits::maxSvgTextures and \ref
 * Render3DLimits::maxSvgTextureBytes before allocating.
 */
class SvgTextureCache {
public:
  /// Creates an empty cache with \p limits. @param limits Caps on texture count and bytes.
  explicit SvgTextureCache(const Render3DLimits& limits = {});

  /**
   * Returns a cached texture for \p source at `widthPx x heightPx`, rendering with Donner only
   * on a cache miss.
   *
   * @param source SVG document text and revision.
   * @param widthPx Target pixel width, nonzero and within limits.
   * @param heightPx Target pixel height, nonzero and within limits.
   */
  Expected<std::shared_ptr<const Texture>, Render3DError> getOrRender(const SvgSource& source,
                                                                      uint32_t widthPx,
                                                                      uint32_t heightPx);

  /// Drops all cached textures and resets byte and entry counts (hit/miss counters remain).
  void clear();

  /// Returns current cache statistics.
  SvgCacheStats stats() const;

private:
  struct CacheKey {
    uint64_t contentHash = 0;
    size_t contentLength = 0;
    uint64_t revision = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::string key;

    bool operator==(const CacheKey& other) const = default;
  };

  struct CacheKeyHash {
    size_t operator()(const CacheKey& k) const noexcept;
  };

  struct Entry {
    std::string svgContent;
    std::shared_ptr<const Texture> texture;
    uint64_t byteSize = 0;
  };

  Render3DLimits limits_;
  std::unordered_map<CacheKey, Entry, CacheKeyHash> entries_;
  uint64_t hits_ = 0;
  uint64_t misses_ = 0;
  uint64_t totalBytes_ = 0;
};

}  // namespace donner::engine::render3d
