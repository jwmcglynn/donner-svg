#include "donner/engine/particles/ParticleRenderer.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

#include "donner/svg/SVGGeometryElement.h"
#include "donner/svg/parser/PathParser.h"
#include "donner/svg/renderer/StrokeParams.h"

namespace donner::engine {

namespace {

std::vector<std::size_t> CollectSortedIndicesForEmitter(const ParticleSystem& system,
                                                        std::size_t emitterIndex,
                                                        SortMode sortMode) {
  std::vector<std::size_t> indices;
  const std::span<const ParticleInstance> all = system.particles();
  indices.reserve(system.activeParticleCount(emitterIndex));
  for (std::size_t i = 0; i < all.size(); ++i) {
    if (all[i].emitterIndex == emitterIndex) {
      indices.push_back(i);
    }
  }
  if (sortMode == SortMode::OldestFirst) {
    std::stable_sort(indices.begin(), indices.end(),
                     [&](std::size_t a, std::size_t b) { return all[a].age > all[b].age; });
  } else if (sortMode == SortMode::YoungestFirst) {
    std::stable_sort(indices.begin(), indices.end(),
                     [&](std::size_t a, std::size_t b) { return all[a].age < all[b].age; });
  }
  return indices;
}

std::string FormatRgbHex(const ParticleColor& color) {
  const css::RGBA rgba = color.toRgba();
  return std::format("#{:02x}{:02x}{:02x}", rgba.r, rgba.g, rgba.b);
}

Path BuildTrailPath(const ParticleSystem& system, const ParticleTrail& trail,
                    const EmitterDescription& desc) {
  PathBuilder builder;
  if (trail.points.size() < 2) {
    return builder.build();
  }
  const Transform2d& worldFromEmitter = system.worldFromEmitterTransform();
  const bool isLocal = (desc.space == SimulationSpace::Local);
  for (std::size_t i = 0; i < trail.points.size(); ++i) {
    const Vector2d pt = isLocal ? worldFromEmitter.transformPosition(trail.points[i].position)
                                : trail.points[i].position;
    if (i == 0) {
      builder.moveTo(pt);
    } else {
      builder.lineTo(pt);
    }
  }
  return builder.build();
}

std::uint8_t ClampByte(double v) {
  return static_cast<std::uint8_t>(std::clamp(std::round(v), 0.0, 255.0));
}

}  // namespace

Path BuildBuiltinParticlePath(BuiltinShapeKind shape, double baseRadius) {
  const double r = std::max(0.5, baseRadius);
  PathBuilder builder;
  switch (shape) {
    case BuiltinShapeKind::Circle: builder.addCircle(Vector2d::Zero(), r); break;
    case BuiltinShapeKind::Square:
      builder.addRect(Box2d(Vector2d(-r, -r), Vector2d(r, r)));
      break;
    case BuiltinShapeKind::Diamond:
      builder.moveTo(Vector2d(0.0, -r))
          .lineTo(Vector2d(r, 0.0))
          .lineTo(Vector2d(0.0, r))
          .lineTo(Vector2d(-r, 0.0))
          .closePath();
      break;
    case BuiltinShapeKind::Star: {
      constexpr int kPoints = 5;
      const double innerR = r * 0.42;
      for (int i = 0; i < kPoints * 2; ++i) {
        const double angle = -std::numbers::pi * 0.5 +
                             static_cast<double>(i) * (std::numbers::pi / static_cast<double>(kPoints));
        const double rad = (i % 2 == 0) ? r : innerR;
        const Vector2d pt(std::cos(angle) * rad, std::sin(angle) * rad);
        if (i == 0) {
          builder.moveTo(pt);
        } else {
          builder.lineTo(pt);
        }
      }
      builder.closePath();
      break;
    }
  }
  return builder.build();
}

Transform2d ComputeWorldFromParticleTransform(const ParticleSystem& system,
                                              const ParticleInstance& particle,
                                              const EmitterDescription& desc) {
  const Vector2d worldPos = system.particleWorldPosition(particle);
  const double scale = std::max(0.0, system.particleWorldSize(particle));

  if (desc.renderMode == RenderMode::StretchedBillboard) {
    const Vector2d worldVel = system.particleWorldVelocity(particle);
    const double speed = worldVel.length();
    const double angle = speed > 1e-6 ? std::atan2(worldVel.y, worldVel.x) : particle.rotation;
    const double stretch = std::max(1.0, desc.lengthScale + speed * desc.velocityScale);
    return Transform2d::Scale(scale * stretch, scale) * Transform2d::Rotate(angle) *
           Transform2d::Translate(worldPos);
  }

  return Transform2d::Scale(scale) * Transform2d::Rotate(particle.rotation) *
         Transform2d::Translate(worldPos);
}

DomParticleRenderer::DomParticleRenderer(svg::SVGDocument& document,
                                         std::optional<svg::SVGGElement> parentGroup)
    : document_(document),
      rootGroup_(svg::SVGGElement::Create(document)),
      defsElement_(svg::SVGDefsElement::Create(document)) {
  rootGroup_.setId("__donner_particles_root");
  if (parentGroup.has_value()) {
    parentGroup->appendChild(rootGroup_);
  } else {
    document_.svgElement().appendChild(rootGroup_);
  }
  rootGroup_.appendChild(defsElement_);
}

std::string DomParticleRenderer::ensureTemplateForEmitter(std::size_t emitterIndex,
                                                          const EmitterDescription& desc) {
  if (desc.visual.kind == VisualKind::SvgElementRef && !desc.visual.svgHref.empty()) {
    return desc.visual.svgHref;
  }

  const std::string tplId = std::format("__donner_particle_tpl_{}", emitterIndex);
  svg::SVGPathElement pathEl = svg::SVGPathElement::Create(document_);
  pathEl.setId(tplId);

  Path geometry;
  if (desc.visual.kind == VisualKind::SvgPath && !desc.visual.svgPathData.empty()) {
    ParseResult<Path> parsed = svg::parser::PathParser::Parse(desc.visual.svgPathData);
    if (parsed.hasResult() && !parsed.result().empty()) {
      geometry = std::move(parsed.result());
    } else {
      geometry = BuildBuiltinParticlePath(desc.visual.builtinShape, desc.visual.baseRadius);
    }
  } else {
    geometry = BuildBuiltinParticlePath(desc.visual.builtinShape, desc.visual.baseRadius);
  }

  pathEl.setSpline(geometry);
  defsElement_.appendChild(pathEl);
  return "#" + tplId;
}

void DomParticleRenderer::ensurePoolsForSystem(const ParticleSystem& system) {
  const std::size_t count = system.totalEmitterCount();
  while (emitterPools_.size() < count) {
    const std::size_t idx = emitterPools_.size();
    const EmitterDescription& desc = system.emitterDescription(idx);
    svg::SVGGElement group = svg::SVGGElement::Create(document_);
    if (desc.blendMode == BlendMode::Additive) {
      group.setStyle("mix-blend-mode: plus-lighter;");
    }
    rootGroup_.appendChild(group);

    EmitterPool pool{
        .group = group,
        .templateHref = ensureTemplateForEmitter(idx, desc),
        .blendMode = desc.blendMode,
        .usePool = {},
        .lastVisibleCount = 0,
    };
    emitterPools_.push_back(std::move(pool));
  }
}

void DomParticleRenderer::sync(const ParticleSystem& system) {
  ensurePoolsForSystem(system);
  visibleUseCount_ = 0;

  const std::span<const ParticleInstance> allParticles = system.particles();
  for (std::size_t e = 0; e < system.totalEmitterCount(); ++e) {
    EmitterPool& pool = emitterPools_[e];
    const EmitterDescription& desc = system.emitterDescription(e);
    const std::vector<std::size_t> indices =
        CollectSortedIndicesForEmitter(system, e, desc.sortMode);

    const std::size_t needed = indices.size();
    while (pool.usePool.size() < needed) {
      svg::SVGUseElement useEl = svg::SVGUseElement::Create(document_);
      useEl.setHref(RcString(pool.templateHref));
      pool.group.appendChild(useEl);
      pool.usePool.push_back(useEl);
    }

    for (std::size_t slot = 0; slot < needed; ++slot) {
      const ParticleInstance& p = allParticles[indices[slot]];
      svg::SVGUseElement& useEl = pool.usePool[slot];
      useEl.setTransform(ComputeWorldFromParticleTransform(system, p, desc));
      const std::string style = std::format("display: inline; fill: {}; opacity: {:.4f};",
                                            FormatRgbHex(p.color),
                                            std::clamp(static_cast<double>(p.color.a), 0.0, 1.0));
      useEl.setStyle(style);
    }

    for (std::size_t slot = needed; slot < pool.lastVisibleCount; ++slot) {
      pool.usePool[slot].setStyle("display: none;");
    }
    pool.lastVisibleCount = needed;
    visibleUseCount_ += needed;
  }

  const std::span<const ParticleTrail> trails = system.trails();
  std::size_t visibleTrails = 0;
  for (const ParticleTrail& trail : trails) {
    if (trail.points.size() < 2) {
      continue;
    }
    const EmitterDescription& desc = system.emitterDescription(trail.emitterIndex);
    if (trailPool_.size() <= visibleTrails) {
      svg::SVGPathElement pathEl = svg::SVGPathElement::Create(document_);
      rootGroup_.appendChild(pathEl);
      trailPool_.push_back(pathEl);
    }

    svg::SVGPathElement& pathEl = trailPool_[visibleTrails++];
    pathEl.setSpline(BuildTrailPath(system, trail, desc));

    ParticleColor trailColor =
        desc.trails.colorOverLifetime.evaluate(trail.particleNormalizedAge, trail.curveLerp);
    trailColor =
        ParticleColor::Multiply(trailColor, desc.trails.colorOverTrail.evaluate(0.0, trail.curveLerp));
    if (desc.trails.inheritParticleColor) {
      trailColor = ParticleColor::Multiply(trailColor, trail.particleColor);
    }
    const double width =
        std::max(0.5, trail.baseWidth * desc.visual.baseRadius * 2.0 *
                          desc.trails.widthOverTrail.evaluate(0.0, trail.curveLerp));
    const std::string style = std::format(
        "display: inline; fill: none; stroke: {}; stroke-width: {:.3f}; stroke-linecap: round; "
        "opacity: {:.4f};",
        FormatRgbHex(trailColor), width, std::clamp(static_cast<double>(trailColor.a), 0.0, 1.0));
    pathEl.setStyle(style);
  }
  for (std::size_t slot = visibleTrails; slot < lastVisibleTrailCount_; ++slot) {
    trailPool_[slot].setStyle("display: none;");
  }
  lastVisibleTrailCount_ = visibleTrails;
}

std::size_t DomParticleRenderer::pooledUseElementCount() const {
  std::size_t total = 0;
  for (const EmitterPool& pool : emitterPools_) {
    total += pool.usePool.size();
  }
  return total;
}

void DirectParticleRenderer::setSourceDocument(const svg::SVGDocument* document) {
  if (sourceDocument_ != document) {
    sourceDocument_ = document;
    cachedPaths_.clear();
  }
}

void DirectParticleRenderer::setSpriteImage(std::size_t runtimeEmitterIndex,
                                            svg::ImageResource image) {
  emitterSprites_[runtimeEmitterIndex] = std::move(image);
}

void DirectParticleRenderer::setDefaultSpriteImage(svg::ImageResource image) {
  defaultSprite_ = std::move(image);
}

const Path& DirectParticleRenderer::resolvePathForEmitter(std::size_t runtimeEmitterIndex,
                                                          const EmitterDescription& desc) {
  if (const auto it = cachedPaths_.find(runtimeEmitterIndex); it != cachedPaths_.end()) {
    return it->second;
  }

  Path resolved;
  if (desc.visual.kind == VisualKind::SvgElementRef && sourceDocument_ != nullptr &&
      !desc.visual.svgHref.empty()) {
    const std::optional<svg::SVGElement> target =
        sourceDocument_->querySelector(desc.visual.svgHref);
    if (target.has_value() && target->isa<svg::SVGGeometryElement>()) {
      if (const std::optional<Path> spline =
              target->cast<svg::SVGGeometryElement>().computedSpline()) {
        resolved = *spline;
      }
    }
  } else if (desc.visual.kind == VisualKind::SvgPath && !desc.visual.svgPathData.empty()) {
    ParseResult<Path> parsed = svg::parser::PathParser::Parse(desc.visual.svgPathData);
    if (parsed.hasResult() && !parsed.result().empty()) {
      resolved = std::move(parsed.result());
    }
  }

  if (resolved.empty()) {
    resolved = BuildBuiltinParticlePath(desc.visual.builtinShape, desc.visual.baseRadius);
  }
  auto [it, _] = cachedPaths_.emplace(runtimeEmitterIndex, std::move(resolved));
  return it->second;
}

const svg::ImageResource* DirectParticleRenderer::findSpriteForEmitter(
    std::size_t runtimeEmitterIndex) const {
  if (const auto it = emitterSprites_.find(runtimeEmitterIndex); it != emitterSprites_.end()) {
    return &it->second;
  }
  return defaultSprite_.has_value() ? &(*defaultSprite_) : nullptr;
}

void DirectParticleRenderer::drawTrailBatch(svg::RendererInterface& renderer,
                                            const ParticleSystem& system, std::size_t emitterIndex,
                                            const EmitterDescription& desc,
                                            const Transform2d& canvasFromWorld,
                                            const Box2d& viewBox) {
  const std::span<const ParticleTrail> trails = system.trails();
  for (const ParticleTrail& trail : trails) {
    if (trail.emitterIndex != emitterIndex || trail.points.size() < 2) {
      continue;
    }
    const Path trailPath = BuildTrailPath(system, trail, desc);
    if (trailPath.empty()) {
      continue;
    }
    ParticleColor trailColor =
        desc.trails.colorOverLifetime.evaluate(trail.particleNormalizedAge, trail.curveLerp);
    trailColor =
        ParticleColor::Multiply(trailColor, desc.trails.colorOverTrail.evaluate(0.0, trail.curveLerp));
    if (desc.trails.inheritParticleColor) {
      trailColor = ParticleColor::Multiply(trailColor, trail.particleColor);
    }
    const css::RGBA rgba = trailColor.toRgba();
    if (rgba.a == 0) {
      continue;
    }
    const double strokeWidth =
        std::max(0.5, trail.baseWidth * desc.visual.baseRadius * 2.0 *
                          desc.trails.widthOverTrail.evaluate(0.0, trail.curveLerp));

    svg::PaintParams paint;
    paint.opacity = static_cast<double>(rgba.a) / 255.0;
    paint.fill = svg::PaintServer::None{};
    paint.stroke = svg::PaintServer::Solid(css::Color(css::RGBA::RGB(rgba.r, rgba.g, rgba.b)));
    paint.strokeOpacity = 1.0;
    paint.viewBox = viewBox;

    svg::StrokeParams stroke;
    stroke.strokeWidth = strokeWidth;
    stroke.lineCap = LineCap::Round;
    stroke.lineJoin = LineJoin::Round;

    renderer.setTransform(canvasFromWorld);
    renderer.setPaint(paint);
    renderer.drawPath(svg::PathShape{.path = &trailPath}, stroke);
  }
}

void DirectParticleRenderer::drawVectorBatch(svg::RendererInterface& renderer,
                                             const ParticleSystem& system, std::size_t emitterIndex,
                                             const EmitterDescription& desc,
                                             std::span<const std::size_t> particleIndices,
                                             const Transform2d& canvasFromWorld,
                                             const Box2d& viewBox) {
  const Path& path = resolvePathForEmitter(emitterIndex, desc);
  if (path.empty()) {
    return;
  }
  const std::span<const ParticleInstance> allParticles = system.particles();
  const svg::PathShape shape{.path = &path, .fillRule = FillRule::NonZero};
  const svg::StrokeParams noStroke;

  for (const std::size_t idx : particleIndices) {
    const ParticleInstance& p = allParticles[idx];
    const css::RGBA rgba = p.color.toRgba();
    if (rgba.a == 0 || p.size <= 1e-6) {
      continue;
    }
    const Transform2d worldFromParticle = ComputeWorldFromParticleTransform(system, p, desc);
    const Transform2d canvasFromParticle = worldFromParticle * canvasFromWorld;

    svg::PaintParams paint;
    paint.opacity = static_cast<double>(rgba.a) / 255.0;
    paint.fill = svg::PaintServer::Solid(css::Color(css::RGBA::RGB(rgba.r, rgba.g, rgba.b)));
    paint.stroke = svg::PaintServer::None{};
    paint.viewBox = viewBox;

    renderer.setTransform(canvasFromParticle);
    renderer.setPaint(paint);
    renderer.drawPath(shape, noStroke);
  }
}

void DirectParticleRenderer::drawSpriteBatch(svg::RendererInterface& renderer,
                                             const ParticleSystem& system,
                                             const EmitterDescription& desc,
                                             const svg::ImageResource& sprite,
                                             std::span<const std::size_t> particleIndices,
                                             const Transform2d& canvasFromWorld,
                                             const svg::RenderViewport& viewport) {
  if (sprite.width <= 0 || sprite.height <= 0 || sprite.data.empty()) {
    return;
  }
  const int dstW = std::max(1, static_cast<int>(std::ceil(viewport.size.x * viewport.devicePixelRatio)));
  const int dstH = std::max(1, static_cast<int>(std::ceil(viewport.size.y * viewport.devicePixelRatio)));
  if (dstW > svg::kMaxImageDimension || dstH > svg::kMaxImageDimension) {
    return;
  }

  // INVARIANT: Batch all sprite particles for an emitter into one ImageResource blit so high
  // particle counts never exceed RendererDrawBudget::kMaximumImageDraws (128).
  const std::size_t byteCount = static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4u;
  spriteScratchBuffer_.assign(byteCount, 0u);

  const std::uint32_t tilesX = desc.textureSheet.enabled ? std::max(1u, desc.textureSheet.tilesX) : 1u;
  const std::uint32_t tilesY = desc.textureSheet.enabled ? std::max(1u, desc.textureSheet.tilesY) : 1u;
  const double tileW = static_cast<double>(sprite.width) / static_cast<double>(tilesX);
  const double tileH = static_cast<double>(sprite.height) / static_cast<double>(tilesY);
  const double baseR = std::max(0.5, desc.visual.baseRadius);
  const Transform2d pixelFromWorld =
      canvasFromWorld * Transform2d::Scale(viewport.devicePixelRatio);
  const bool additive = (desc.blendMode == BlendMode::Additive);
  const std::span<const ParticleInstance> allParticles = system.particles();

  for (const std::size_t idx : particleIndices) {
    const ParticleInstance& p = allParticles[idx];
    if (p.color.a <= 1e-4f || p.size <= 1e-6) {
      continue;
    }

    const Transform2d worldFromParticle = ComputeWorldFromParticleTransform(system, p, desc);
    const Transform2d pixelFromParticle = worldFromParticle * pixelFromWorld;
    const double det = pixelFromParticle.determinant();
    if (!std::isfinite(det) || std::abs(det) < 1e-9) {
      continue;
    }
    const Transform2d particleFromPixel = pixelFromParticle.inverse();
    const Box2d localBounds(Vector2d(-baseR, -baseR), Vector2d(baseR, baseR));
    const Box2d dstBox = pixelFromParticle.transformBox(localBounds);

    const int minX = std::max(0, static_cast<int>(std::floor(dstBox.topLeft.x)));
    const int minY = std::max(0, static_cast<int>(std::floor(dstBox.topLeft.y)));
    const int maxX = std::min(dstW - 1, static_cast<int>(std::ceil(dstBox.bottomRight.x)));
    const int maxY = std::min(dstH - 1, static_cast<int>(std::ceil(dstBox.bottomRight.y)));
    if (minX > maxX || minY > maxY) {
      continue;
    }

    const std::uint32_t frame = p.textureFrame % (tilesX * tilesY);
    const std::uint32_t tileCol = frame % tilesX;
    const std::uint32_t tileRow = frame / tilesX;
    const double tileOriginX = static_cast<double>(tileCol) * tileW;
    const double tileOriginY = static_cast<double>(tileRow) * tileH;

    for (int py = minY; py <= maxY; ++py) {
      for (int px = minX; px <= maxX; ++px) {
        const Vector2d local =
            particleFromPixel.transformPosition(Vector2d(px + 0.5, py + 0.5));
        const double u = (local.x + baseR) / (2.0 * baseR);
        const double v = (local.y + baseR) / (2.0 * baseR);
        if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
          continue;
        }
        const int sx = std::clamp(static_cast<int>(tileOriginX + u * tileW), 0, sprite.width - 1);
        const int sy = std::clamp(static_cast<int>(tileOriginY + v * tileH), 0, sprite.height - 1);
        const std::size_t srcIdx =
            (static_cast<std::size_t>(sy) * static_cast<std::size_t>(sprite.width) +
             static_cast<std::size_t>(sx)) *
            4u;

        const double srcA =
            (static_cast<double>(sprite.data[srcIdx + 3]) / 255.0) * static_cast<double>(p.color.a);
        if (srcA <= 1e-4) {
          continue;
        }
        const double srcR =
            (static_cast<double>(sprite.data[srcIdx + 0]) / 255.0) * static_cast<double>(p.color.r);
        const double srcG =
            (static_cast<double>(sprite.data[srcIdx + 1]) / 255.0) * static_cast<double>(p.color.g);
        const double srcB =
            (static_cast<double>(sprite.data[srcIdx + 2]) / 255.0) * static_cast<double>(p.color.b);

        const std::size_t dstIdx =
            (static_cast<std::size_t>(py) * static_cast<std::size_t>(dstW) +
             static_cast<std::size_t>(px)) *
            4u;
        const double dstA = static_cast<double>(spriteScratchBuffer_[dstIdx + 3]) / 255.0;
        const double dstR = static_cast<double>(spriteScratchBuffer_[dstIdx + 0]) / 255.0;
        const double dstG = static_cast<double>(spriteScratchBuffer_[dstIdx + 1]) / 255.0;
        const double dstB = static_cast<double>(spriteScratchBuffer_[dstIdx + 2]) / 255.0;

        if (additive) {
          const double outA = std::min(1.0, dstA + srcA);
          const double outPr = std::min(1.0, dstR * dstA + srcR * srcA);
          const double outPg = std::min(1.0, dstG * dstA + srcG * srcA);
          const double outPb = std::min(1.0, dstB * dstA + srcB * srcA);
          const double invA = outA > 1e-6 ? 1.0 / outA : 0.0;
          spriteScratchBuffer_[dstIdx + 0] = ClampByte(outPr * invA * 255.0);
          spriteScratchBuffer_[dstIdx + 1] = ClampByte(outPg * invA * 255.0);
          spriteScratchBuffer_[dstIdx + 2] = ClampByte(outPb * invA * 255.0);
          spriteScratchBuffer_[dstIdx + 3] = ClampByte(outA * 255.0);
        } else {
          const double outA = srcA + dstA * (1.0 - srcA);
          const double invA = outA > 1e-6 ? 1.0 / outA : 0.0;
          const double outR = (srcR * srcA + dstR * dstA * (1.0 - srcA)) * invA;
          const double outG = (srcG * srcA + dstG * dstA * (1.0 - srcA)) * invA;
          const double outB = (srcB * srcA + dstB * dstA * (1.0 - srcA)) * invA;
          spriteScratchBuffer_[dstIdx + 0] = ClampByte(outR * 255.0);
          spriteScratchBuffer_[dstIdx + 1] = ClampByte(outG * 255.0);
          spriteScratchBuffer_[dstIdx + 2] = ClampByte(outB * 255.0);
          spriteScratchBuffer_[dstIdx + 3] = ClampByte(outA * 255.0);
        }
      }
    }
  }

  svg::ImageResource composite;
  composite.width = dstW;
  composite.height = dstH;
  composite.data = spriteScratchBuffer_;

  svg::ImageParams params;
  params.targetRect = Box2d(Vector2d::Zero(), viewport.size);
  params.opacity = 1.0;

  renderer.setTransform(Transform2d());
  renderer.drawImage(composite, params);
}

void DirectParticleRenderer::draw(svg::RendererInterface& renderer, const ParticleSystem& system,
                                  const svg::RenderViewport& viewport,
                                  const DirectRenderOptions& options) {
  const Box2d viewBox(Vector2d::Zero(), viewport.size);
  if (options.manageFrame) {
    renderer.beginFrame(viewport);
  }

  if (options.backgroundColor.has_value()) {
    const css::RGBA bg = *options.backgroundColor;
    svg::PaintParams bgPaint;
    bgPaint.opacity = static_cast<double>(bg.a) / 255.0;
    bgPaint.fill = svg::PaintServer::Solid(css::Color(css::RGBA::RGB(bg.r, bg.g, bg.b)));
    bgPaint.viewBox = viewBox;
    renderer.setTransform(Transform2d());
    renderer.setPaint(bgPaint);
    renderer.drawRect(viewBox, svg::StrokeParams{});
  }

  for (std::size_t e = 0; e < system.totalEmitterCount(); ++e) {
    const EmitterDescription& desc = system.emitterDescription(e);
    const std::vector<std::size_t> indices =
        CollectSortedIndicesForEmitter(system, e, desc.sortMode);

    const bool hasTrails = desc.trails.enabled && !system.trails().empty();
    if (indices.empty() && !hasTrails) {
      continue;
    }

    const bool additive = (desc.blendMode == BlendMode::Additive);
    if (additive) {
      renderer.pushIsolatedLayer(1.0, svg::MixBlendMode::PlusLighter);
    }

    if (hasTrails) {
      drawTrailBatch(renderer, system, e, desc, options.canvasFromWorld, viewBox);
    }

    if (!indices.empty()) {
      const svg::ImageResource* sprite =
          desc.visual.kind == VisualKind::Sprite ? findSpriteForEmitter(e) : nullptr;
      if (sprite != nullptr) {
        drawSpriteBatch(renderer, system, desc, *sprite, indices, options.canvasFromWorld, viewport);
      } else {
        drawVectorBatch(renderer, system, e, desc, indices, options.canvasFromWorld, viewBox);
      }
    }

    if (additive) {
      renderer.popIsolatedLayer();
    }
  }

  if (options.manageFrame) {
    renderer.endFrame();
  }
}

}  // namespace donner::engine
