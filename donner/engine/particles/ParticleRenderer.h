#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/css/Color.h"
#include "donner/engine/particles/ParticleSimulator.h"
#include "donner/svg/SVGDefsElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGPathElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/resources/ImageResource.h"

namespace donner::engine {

/// Build a centered vector \ref Path for a built-in particle shape at \p baseRadius.
[[nodiscard]] Path BuildBuiltinParticlePath(BuiltinShapeKind shape, double baseRadius);

/**
 * Compute the `worldFromParticle` transform for a live particle.
 *
 * Applies billboard scale/rotation/translation or stretched-billboard elongation along velocity.
 *
 * @param system Owning particle system.
 * @param particle Live particle instance.
 * @param desc Emitter description for \p particle.
 * @return Transform mapping particle-local coordinates into world coordinates.
 */
[[nodiscard]] Transform2d ComputeWorldFromParticleTransform(const ParticleSystem& system,
                                                            const ParticleInstance& particle,
                                                            const EmitterDescription& desc);

/**
 * Renders live particles into an \ref svg::SVGDocument using a reusable pool of `<use>` elements
 * (and pooled `<path>` elements for ribbon trails).
 *
 * Elements are created lazily up to each emitter's `maxParticles` and toggled via `display: none`
 * when inactive, avoiding per-frame DOM allocation churn.
 */
class DomParticleRenderer {
public:
  /**
   * Construct a DOM renderer attached to \p document.
   *
   * Creates a root `<g>` container under the document's `<svg>` element (or under \p parentGroup
   * when provided) and a `<defs>` container for built-in particle templates.
   *
   * @param document Target SVG document that must outlive this renderer.
   * @param parentGroup Optional parent `<g>` inside \p document.
   */
  explicit DomParticleRenderer(svg::SVGDocument& document,
                               std::optional<svg::SVGGElement> parentGroup = std::nullopt);

  /**
   * Synchronize pooled `<use>` and trail `<path>` elements with the current state of \p system.
   *
   * @param system Particle system to project into the SVG DOM.
   */
  void sync(const ParticleSystem& system);

  /// Root `<g>` container holding all emitter groups.
  [[nodiscard]] svg::SVGGElement rootGroup() const { return rootGroup_; }

  /// Total `<use>` elements currently allocated across all emitter pools.
  [[nodiscard]] std::size_t pooledUseElementCount() const;

  /// Number of `<use>` elements currently visible after the most recent \ref sync call.
  [[nodiscard]] std::size_t visibleUseElementCount() const { return visibleUseCount_; }

  /// Total `<path>` elements currently allocated in the trail pool.
  [[nodiscard]] std::size_t pooledTrailElementCount() const { return trailPool_.size(); }

private:
  struct EmitterPool {
    svg::SVGGElement group;
    std::string templateHref;
    BlendMode blendMode = BlendMode::Normal;
    std::vector<svg::SVGUseElement> usePool;
    std::size_t lastVisibleCount = 0;
  };

  void ensurePoolsForSystem(const ParticleSystem& system);
  std::string ensureTemplateForEmitter(std::size_t emitterIndex, const EmitterDescription& desc);

  svg::SVGDocument& document_;
  svg::SVGGElement rootGroup_;
  svg::SVGDefsElement defsElement_;
  std::vector<EmitterPool> emitterPools_;
  std::vector<svg::SVGPathElement> trailPool_;
  std::size_t lastVisibleTrailCount_ = 0;
  std::size_t visibleUseCount_ = 0;
};

/// Options controlling a \ref DirectParticleRenderer::draw pass.
struct DirectRenderOptions {
  /// When true, calls `beginFrame` before drawing and `endFrame` after drawing.
  bool manageFrame = true;
  /// Optional solid background fill drawn at the start of the pass.
  std::optional<css::RGBA> backgroundColor;
  /// Transform mapping simulation world coordinates into canvas coordinates (`canvasFromWorld`).
  Transform2d canvasFromWorld;
};

/**
 * High-throughput particle renderer that submits particle instances directly to Donner's
 * \ref svg::RendererInterface without mutating the SVG DOM or running style/layout passes.
 *
 * Vector shapes (`BuiltinShape`, `SvgPath`, `SvgElementRef`) are cached as immutable \ref Path
 * geometry and submitted per instance via `setTransform` + `setPaint` + `drawPath`. Sprite and
 * flipbook texture-sheet particles are software-composited into a single RGBA layer per emitter
 * and uploaded with one `drawImage` call so large sprite counts stay within renderer image-draw
 * budgets.
 */
class DirectParticleRenderer {
public:
  /// Attach an optional source SVG document used to resolve `SvgElementRef` `#id` paths.
  void setSourceDocument(const svg::SVGDocument* document);

  /// Bind a decoded sprite or texture-sheet image to a specific runtime emitter index.
  void setSpriteImage(std::size_t runtimeEmitterIndex, svg::ImageResource image);

  /// Bind a default fallback sprite image used when an emitter has `VisualKind::Sprite`.
  void setDefaultSpriteImage(svg::ImageResource image);

  /// Clear cached vector paths (call if the source document geometry changed).
  void invalidatePathCache() { cachedPaths_.clear(); }

  /**
   * Draw all active particles and ribbon trails of \p system onto \p renderer.
   *
   * @param renderer Target Donner renderer backend (TinySkia, Geode, or custom).
   * @param system Particle system to render.
   * @param viewport Render viewport dimensions and device pixel ratio.
   * @param options Frame management, background fill, and world-to-canvas transform.
   */
  void draw(svg::RendererInterface& renderer, const ParticleSystem& system,
            const svg::RenderViewport& viewport, const DirectRenderOptions& options = {});

private:
  const Path& resolvePathForEmitter(std::size_t runtimeEmitterIndex,
                                    const EmitterDescription& desc);
  const svg::ImageResource* findSpriteForEmitter(std::size_t runtimeEmitterIndex) const;

  void drawTrailBatch(svg::RendererInterface& renderer, const ParticleSystem& system,
                      std::size_t emitterIndex, const EmitterDescription& desc,
                      const Transform2d& canvasFromWorld, const Box2d& viewBox);
  void drawVectorBatch(svg::RendererInterface& renderer, const ParticleSystem& system,
                       std::size_t emitterIndex, const EmitterDescription& desc,
                       std::span<const std::size_t> particleIndices,
                       const Transform2d& canvasFromWorld, const Box2d& viewBox);
  void drawSpriteBatch(svg::RendererInterface& renderer, const ParticleSystem& system,
                       const EmitterDescription& desc, const svg::ImageResource& sprite,
                       std::span<const std::size_t> particleIndices,
                       const Transform2d& canvasFromWorld, const svg::RenderViewport& viewport);

  const svg::SVGDocument* sourceDocument_ = nullptr;
  std::unordered_map<std::size_t, Path> cachedPaths_;
  std::unordered_map<std::size_t, svg::ImageResource> emitterSprites_;
  std::optional<svg::ImageResource> defaultSprite_;
  std::vector<std::uint8_t> spriteScratchBuffer_;
};

}  // namespace donner::engine
