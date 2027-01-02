#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/css/Color.h"
#include "donner/engine/particles/ParticleTypes.h"
#include "donner/svg/SVGDocument.h"

namespace donner::engine {

/// Rendering backend path selected for a preview strip.
enum class PreviewRenderMode : std::uint8_t {
  Direct,  ///< Use \ref DirectParticleRenderer directly on \ref svg::RendererInterface.
  Dom,     ///< Use \ref DomParticleRenderer with a `<use>` element pool inside an SVGDocument.
};

/// Configuration for rendering a particle effect as a horizontal row of PNG frames.
struct ParticlePreviewOptions {
  std::uint32_t frameCount = 8;                      ///< Number of frames stitched side by side.
  std::uint32_t frameWidth = 128;                    ///< Width of each frame, in pixels.
  std::uint32_t frameHeight = 128;                   ///< Height of each frame, in pixels.
  double durationSeconds = 1.0;                      ///< Total time span sampled across frames.
  double fixedTimestep = 1.0 / 60.0;                 ///< Fixed simulation step size, in seconds.
  std::optional<std::uint64_t> seedOverride;         ///< Optional deterministic seed override.
  PreviewRenderMode renderMode = PreviewRenderMode::Direct;  ///< Direct or DOM rendering path.
  css::RGBA backgroundColor = css::RGBA(18, 20, 28, 255);    ///< Frame background fill color.
};

/// Horizontal strip of rendered RGBA frames.
struct ParticlePreviewStrip {
  std::uint32_t width = 0;            ///< Total strip width (`frameCount * frameWidth`).
  std::uint32_t height = 0;           ///< Strip height (`frameHeight`).
  std::vector<std::uint8_t> rgba;     ///< Tightly packed unpremultiplied RGBA8 pixels.
};

/**
 * Simulate \p effect and render a horizontal strip of frames using Donner.
 *
 * Enforces \ref ParticleLimits on frame count and image dimensions before allocating buffers.
 *
 * @param effect Validated particle effect description.
 * @param options Frame count, dimensions, timestep, seed, and render mode.
 * @param sourceDocument Optional source SVG document for `#id` visual references.
 * @return Rendered RGBA strip image, or a \ref ParticleError on validation or limit failure.
 */
[[nodiscard]] Expected<ParticlePreviewStrip, ParticleError> RenderParticlePreviewStrip(
    const ParticleEffectDescription& effect, const ParticlePreviewOptions& options = {},
    const svg::SVGDocument* sourceDocument = nullptr);

/**
 * Simulate \p effect and write the rendered horizontal strip to \p outputPngPath.
 *
 * @param effect Validated particle effect description.
 * @param outputPngPath Destination PNG file path.
 * @param options Frame count, dimensions, timestep, seed, and render mode.
 * @param sourceDocument Optional source SVG document for `#id` visual references.
 * @return Void on success, or a \ref ParticleError on validation, limit, or I/O failure.
 */
[[nodiscard]] Expected<void, ParticleError> WriteParticlePreviewStripPng(
    const ParticleEffectDescription& effect, const std::string& outputPngPath,
    const ParticlePreviewOptions& options = {}, const svg::SVGDocument* sourceDocument = nullptr);

/// Built-in sample burst effect for quick CLI previews.
[[nodiscard]] ParticleEffectDescription MakeDefaultPreviewEffect();

}  // namespace donner::engine
