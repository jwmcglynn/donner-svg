#include "donner/engine/particles/ParticlePreview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "donner/base/Transform.h"
#include "donner/engine/particles/ParticleLimits.h"
#include "donner/engine/particles/ParticleRenderer.h"
#include "donner/engine/particles/ParticleSimulator.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererImageIO.h"

namespace donner::engine {

namespace {

Expected<void, ParticleError> ValidatePreviewOptions(const ParticlePreviewOptions& options) {
  if (options.frameCount == 0 || options.frameCount > ParticleLimits::kMaxPreviewFrames) {
    return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                    "Preview frameCount must be in [1, kMaxPreviewFrames]"});
  }
  if (options.frameWidth == 0 || options.frameHeight == 0 ||
      options.frameWidth > ParticleLimits::kMaxPreviewFrameDimension ||
      options.frameHeight > ParticleLimits::kMaxPreviewFrameDimension) {
    return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                    "Preview frame dimensions exceed limits"});
  }
  const std::uint64_t totalWidth = static_cast<std::uint64_t>(options.frameCount) *
                                   static_cast<std::uint64_t>(options.frameWidth);
  if (totalWidth > ParticleLimits::kMaxPreviewStripWidth) {
    return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                    "Preview strip total width exceeds kMaxPreviewStripWidth"});
  }
  if (!std::isfinite(options.durationSeconds) || options.durationSeconds <= 0.0 ||
      !std::isfinite(options.fixedTimestep) || options.fixedTimestep <= 0.0) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                    "Preview duration and fixedTimestep must be positive"});
  }
  return {};
}

void CopyFrameIntoStrip(const svg::RendererBitmap& bitmap, std::uint32_t frameIndex,
                        std::uint32_t frameWidth, std::uint32_t frameHeight,
                        ParticlePreviewStrip& strip) {
  if (bitmap.empty()) {
    return;
  }
  const std::uint32_t copyW =
      std::min(frameWidth, static_cast<std::uint32_t>(std::max(0, bitmap.dimensions.x)));
  const std::uint32_t copyH =
      std::min(frameHeight, static_cast<std::uint32_t>(std::max(0, bitmap.dimensions.y)));
  const std::size_t dstOffsetX = static_cast<std::size_t>(frameIndex) * frameWidth;

  for (std::uint32_t y = 0; y < copyH; ++y) {
    const std::uint8_t* srcRow =
        bitmap.pixels.data() + static_cast<std::size_t>(y) * bitmap.rowBytes;
    std::uint8_t* dstRow =
        strip.rgba.data() + (static_cast<std::size_t>(y) * strip.width + dstOffsetX) * 4u;
    std::memcpy(dstRow, srcRow, static_cast<std::size_t>(copyW) * 4u);
  }
}

}  // namespace

ParticleEffectDescription MakeDefaultPreviewEffect() {
  EmitterDescription emitter;
  emitter.name = "preview_burst";
  emitter.duration = 1.0;
  emitter.loop = false;
  emitter.maxParticles = 128;
  emitter.seed = 42;
  emitter.startLifetime = MinMaxCurve::Between(0.45, 0.85);
  emitter.startSpeed = MinMaxCurve::Between(35.0, 95.0);
  emitter.startSize = MinMaxCurve::Between(0.7, 1.4);
  emitter.startRotation = MinMaxCurve::Between(0.0, 6.2831853);
  emitter.startColor = MinMaxGradient::Between(ParticleColor(1.0f, 0.9f, 0.35f, 1.0f),
                                               ParticleColor(1.0f, 0.45f, 0.15f, 1.0f));
  emitter.gravity = Vector2d(0.0, 120.0);
  emitter.emission.rateOverTime = MinMaxCurve::Constant(24.0);
  emitter.emission.bursts.push_back(Burst{.time = 0.0, .minCount = 24, .maxCount = 24});
  emitter.shape.type = ShapeType::Circle;
  emitter.shape.radius = 6.0;
  emitter.sizeOverLifetime.enabled = true;
  emitter.sizeOverLifetime.curve = MinMaxCurve::FromCurve(AnimationCurve::Linear(1.0, 0.15));
  emitter.colorOverLifetime.enabled = true;
  emitter.colorOverLifetime.gradient = MinMaxGradient::FromGradient(ColorGradient::Linear(
      ParticleColor(1.0f, 1.0f, 1.0f, 1.0f), ParticleColor(0.95f, 0.25f, 0.1f, 0.0f)));
  emitter.rotationOverLifetime.enabled = true;
  emitter.rotationOverLifetime.angularVelocity = MinMaxCurve::Between(-3.0, 3.0);
  emitter.blendMode = BlendMode::Additive;
  emitter.visual.kind = VisualKind::BuiltinShape;
  emitter.visual.builtinShape = BuiltinShapeKind::Star;
  emitter.visual.baseRadius = 5.0;
  return ParticleEffectDescription::FromEmitter(std::move(emitter));
}

Expected<ParticlePreviewStrip, ParticleError> RenderParticlePreviewStrip(
    const ParticleEffectDescription& effect, const ParticlePreviewOptions& options,
    const svg::SVGDocument* sourceDocument) {
  if (auto r = ValidatePreviewOptions(options); !r) {
    return Unexpected(r.error());
  }
  Expected<ParticleSystem, ParticleError> system = ParticleSystem::Create(effect);
  if (!system) {
    return Unexpected(system.error());
  }
  if (options.seedOverride.has_value()) {
    system->restart(options.seedOverride);
  } else {
    system->play();
  }

  const Vector2d center(static_cast<double>(options.frameWidth) * 0.5,
                        static_cast<double>(options.frameHeight) * 0.5);
  system->setEmitterTransform(Transform2d::Translate(center));

  ParticlePreviewStrip strip;
  strip.width = options.frameCount * options.frameWidth;
  strip.height = options.frameHeight;
  strip.rgba.assign(
      static_cast<std::size_t>(strip.width) * static_cast<std::size_t>(strip.height) * 4u, 0u);

  svg::Renderer renderer;
  const svg::RenderViewport viewport{
      .size = Vector2d(static_cast<double>(options.frameWidth),
                       static_cast<double>(options.frameHeight)),
      .devicePixelRatio = 1.0,
  };

  std::optional<svg::SVGDocument> domDoc;
  std::optional<DomParticleRenderer> domRenderer;
  DirectParticleRenderer directRenderer;
  if (options.renderMode == PreviewRenderMode::Dom) {
    domDoc.emplace();
    domDoc->setCanvasSize(static_cast<int>(options.frameWidth),
                          static_cast<int>(options.frameHeight));
    svg::SVGRectElement bg = svg::SVGRectElement::Create(*domDoc);
    bg.setWidth(Lengthd(options.frameWidth, Lengthd::Unit::Px));
    bg.setHeight(Lengthd(options.frameHeight, Lengthd::Unit::Px));
    bg.setStyle(std::format("fill: #{:02x}{:02x}{:02x}; opacity: {:.4f};",
                            options.backgroundColor.r, options.backgroundColor.g,
                            options.backgroundColor.b,
                            static_cast<double>(options.backgroundColor.a) / 255.0));
    domDoc->svgElement().appendChild(bg);
    domRenderer.emplace(*domDoc);
  } else {
    directRenderer.setSourceDocument(sourceDocument);
  }

  const double interval =
      options.frameCount > 1 ? options.durationSeconds / static_cast<double>(options.frameCount - 1)
                             : options.durationSeconds;

  for (std::uint32_t frame = 0; frame < options.frameCount; ++frame) {
    const double targetTime =
        frame == 0 ? options.fixedTimestep : static_cast<double>(frame) * interval;
    const double delta = targetTime - system->elapsedTime();
    if (delta > 0.0) {
      system->stepFixed(delta, options.fixedTimestep);
    }

    if (options.renderMode == PreviewRenderMode::Dom) {
      domRenderer->sync(*system);
      renderer.draw(*domDoc);
    } else {
      DirectRenderOptions directOpts;
      directOpts.manageFrame = true;
      directOpts.backgroundColor = options.backgroundColor;
      directRenderer.draw(renderer, *system, viewport, directOpts);
    }

    const svg::RendererBitmap snapshot = renderer.takeSnapshot();
    CopyFrameIntoStrip(snapshot, frame, options.frameWidth, options.frameHeight, strip);
  }

  return strip;
}

Expected<void, ParticleError> WriteParticlePreviewStripPng(const ParticleEffectDescription& effect,
                                                           const std::string& outputPngPath,
                                                           const ParticlePreviewOptions& options,
                                                           const svg::SVGDocument* sourceDocument) {
  Expected<ParticlePreviewStrip, ParticleError> strip =
      RenderParticlePreviewStrip(effect, options, sourceDocument);
  if (!strip) {
    return Unexpected(strip.error());
  }
  const bool ok = svg::RendererImageIO::writeRgbaPixelsToPngFile(outputPngPath.c_str(), strip->rgba,
                                                                 static_cast<int>(strip->width),
                                                                 static_cast<int>(strip->height));
  if (!ok) {
    return Unexpected(ParticleError{ParticleError::Code::IoError,
                                    "Failed to write preview PNG: " + outputPngPath});
  }
  return {};
}

}  // namespace donner::engine
