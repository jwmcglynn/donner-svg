#include "donner/engine/particles/ParticleSimulator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace donner::engine {

namespace {

constexpr double kDegToRad = std::numbers::pi / 180.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

std::uint64_t HashUint64(std::uint64_t x) {
  x += 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

double HashGrid2D(std::int64_t ix, std::int64_t iy, std::uint64_t seed) {
  const std::uint64_t h = HashUint64(static_cast<std::uint64_t>(ix) * 0x517CC1B727220A95ULL ^
                                     static_cast<std::uint64_t>(iy) * 0x9E3779B97F4A7C15ULL ^ seed);
  return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0) * 2.0 - 1.0;
}

double Fade(double t) {
  return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

double ValueNoise2D(double x, double y, std::uint64_t seed) {
  const double fx = std::floor(x);
  const double fy = std::floor(y);
  const auto ix = static_cast<std::int64_t>(fx);
  const auto iy = static_cast<std::int64_t>(fy);
  const double tx = Fade(x - fx);
  const double ty = Fade(y - fy);

  const double v00 = HashGrid2D(ix, iy, seed);
  const double v10 = HashGrid2D(ix + 1, iy, seed);
  const double v01 = HashGrid2D(ix, iy + 1, seed);
  const double v11 = HashGrid2D(ix + 1, iy + 1, seed);

  const double nx0 = v00 + (v10 - v00) * tx;
  const double nx1 = v01 + (v11 - v01) * tx;
  return nx0 + (nx1 - nx0) * ty;
}

double FractalNoise2D(double x, double y, std::uint32_t octaves, std::uint64_t seed) {
  double sum = 0.0;
  double amplitude = 1.0;
  double frequency = 1.0;
  double norm = 0.0;
  const std::uint32_t count = std::clamp(octaves, 1u, ParticleLimits::kMaxNoiseOctaves);
  for (std::uint32_t i = 0; i < count; ++i) {
    sum += amplitude * ValueNoise2D(x * frequency, y * frequency, seed + i * 0x9E3779B9ULL);
    norm += amplitude;
    amplitude *= 0.5;
    frequency *= 2.0;
  }
  return norm > 0.0 ? sum / norm : 0.0;
}

void SampleEmissionShape(const ShapeModule& shape, ParticleRng& rng, Vector2d& outPos,
                         Vector2d& outDir) {
  outPos = Vector2d::Zero();
  outDir = Vector2d(0.0, -1.0);
  if (!shape.enabled) {
    return;
  }

  const double arcRad = std::clamp(shape.arcDegrees, 0.0, 360.0) * kDegToRad;
  switch (shape.type) {
    case ShapeType::Point: {
      const double angle = arcRad > 0.0 ? rng.range(0.0, arcRad) : 0.0;
      outDir = Vector2d(std::cos(angle), std::sin(angle));
      break;
    }
    case ShapeType::Circle: {
      const double angle = arcRad > 0.0 ? rng.range(0.0, arcRad) : 0.0;
      const double r = shape.radius * std::sqrt(rng.nextDouble());
      const Vector2d radial(std::cos(angle), std::sin(angle));
      outPos = radial * r;
      outDir = radial;
      break;
    }
    case ShapeType::CircleEdge: {
      const double angle = arcRad > 0.0 ? rng.range(0.0, arcRad) : 0.0;
      const Vector2d radial(std::cos(angle), std::sin(angle));
      outPos = radial * shape.radius;
      outDir = radial;
      break;
    }
    case ShapeType::Cone: {
      const double halfAngleRad = shape.angleDegrees * kDegToRad;
      const double t = rng.range(-1.0, 1.0);
      const double dirAngle = -std::numbers::pi * 0.5 + t * halfAngleRad;
      outDir = Vector2d(std::cos(dirAngle), std::sin(dirAngle));
      const double baseOffset = t * shape.radius;
      const double axialDist = shape.length > 0.0 ? rng.range(0.0, shape.length) : 0.0;
      outPos = Vector2d(baseOffset, 0.0) + outDir * axialDist;
      break;
    }
    case ShapeType::Edge: {
      const double offset = rng.range(-shape.radius, shape.radius);
      outPos = Vector2d(offset, 0.0);
      outDir = Vector2d(0.0, -1.0);
      break;
    }
    case ShapeType::Box: {
      outPos = Vector2d(rng.range(-shape.boxSize.x * 0.5, shape.boxSize.x * 0.5),
                        rng.range(-shape.boxSize.y * 0.5, shape.boxSize.y * 0.5));
      outDir = Vector2d(0.0, -1.0);
      break;
    }
  }

  if (shape.randomDirectionAmount > 0.0) {
    const double randAngle = rng.range(0.0, kTwoPi);
    const Vector2d randDir(std::cos(randAngle), std::sin(randAngle));
    const double w = std::clamp(shape.randomDirectionAmount, 0.0, 1.0);
    const Vector2d blended = outDir * (1.0 - w) + randDir * w;
    const double len = blended.length();
    outDir = len > 1e-9 ? blended / len : randDir;
  }
}

void HashDouble(std::uint64_t& hash, double value) {
  // INVARIANT: Canonicalize -0.0 and quantize to 1e-7 so floating-point rounding noise does not
  // perturb cross-platform replay hashes.
  const double canonical = (value == 0.0) ? 0.0 : value;
  const auto quantized = static_cast<std::int64_t>(std::round(canonical * 1e6));
  const auto bits = static_cast<std::uint64_t>(quantized);
  hash ^= bits;
  hash *= 0x100000001B3ULL;
}

void HashUint64Value(std::uint64_t& hash, std::uint64_t bits) {
  hash ^= bits;
  hash *= 0x100000001B3ULL;
}

}  // namespace

std::uint64_t ParticleRng::nextUint64() {
  state_ += 0x9E3779B97F4A7C15ULL;
  std::uint64_t z = state_;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}

double ParticleRng::nextDouble() {
  return static_cast<double>(nextUint64() >> 11) * (1.0 / 9007199254740992.0);
}

double ParticleRng::range(double minValue, double maxValue) {
  if (minValue >= maxValue) {
    return minValue;
  }
  return minValue + (maxValue - minValue) * nextDouble();
}

std::uint32_t ParticleRng::rangeUint32(std::uint32_t minValue, std::uint32_t maxValue) {
  if (minValue >= maxValue) {
    return minValue;
  }
  const std::uint64_t span = static_cast<std::uint64_t>(maxValue - minValue) + 1u;
  return minValue + static_cast<std::uint32_t>(nextUint64() % span);
}

Expected<ParticleSystem, ParticleError> ParticleSystem::Create(ParticleEffectDescription effect) {
  if (auto r = effect.validate(); !r) {
    return Unexpected(r.error());
  }
  return ParticleSystem(std::move(effect));
}

ParticleSystem::ParticleSystem(ParticleEffectDescription effect) : effect_(std::move(effect)) {
  initializeEmitters(std::nullopt);
}

void ParticleSystem::initializeEmitters(std::optional<std::uint64_t> seedOverride) {
  emitterStates_.clear();
  particles_.clear();
  trails_.clear();
  elapsedTime_ = 0.0;
  fixedAccumulator_ = 0.0;
  nextParticleId_ = 1;
  paused_ = false;
  playing_ = false;

  const std::size_t rootCount = effect_.emitters.size();
  const std::size_t subCount = effect_.subEmitters.size();
  emitterStates_.reserve(rootCount + subCount);

  bool anyAutoPlay = false;
  for (std::size_t i = 0; i < rootCount; ++i) {
    const EmitterDescription& desc = effect_.emitters[i];
    EmitterRuntime rt;
    rt.isSubEmitter = false;
    rt.sourceIndex = i;
    rt.emitting = desc.playOnAwake;
    const std::uint64_t seed = seedOverride.has_value()
                                   ? (i == 0 ? *seedOverride : HashUint64(*seedOverride + i))
                                   : desc.seed;
    rt.rng = ParticleRng(seed);
    rt.delayRemaining = std::max(0.0, desc.startDelay.evaluate(0.0, rt.rng.nextDouble()));
    rt.burstStates.resize(desc.emission.bursts.size());
    if (desc.playOnAwake) {
      anyAutoPlay = true;
    }
    emitterStates_.push_back(std::move(rt));
  }

  for (std::size_t i = 0; i < subCount; ++i) {
    const EmitterDescription& desc = effect_.subEmitters[i];
    EmitterRuntime rt;
    rt.isSubEmitter = true;
    rt.sourceIndex = i;
    rt.emitting = false;
    const std::uint64_t seed =
        seedOverride.has_value() ? HashUint64(*seedOverride + rootCount + i) : desc.seed;
    rt.rng = ParticleRng(seed);
    rt.burstStates.resize(desc.emission.bursts.size());
    emitterStates_.push_back(std::move(rt));
  }

  playing_ = anyAutoPlay;

  if (playing_) {
    double maxPrewarm = 0.0;
    for (std::size_t i = 0; i < rootCount; ++i) {
      const EmitterDescription& desc = effect_.emitters[i];
      if (desc.playOnAwake && desc.loop && desc.prewarm) {
        maxPrewarm = std::max(maxPrewarm, desc.duration);
      }
    }
    if (maxPrewarm > 0.0) {
      const std::uint32_t steps =
          static_cast<std::uint32_t>(std::ceil(maxPrewarm / kDefaultFixedTimestep));
      for (std::uint32_t s = 0; s < steps; ++s) {
        step(kDefaultFixedTimestep);
      }
      elapsedTime_ = 0.0;
    }
  }
}

const EmitterDescription& ParticleSystem::emitterDescription(
    std::size_t runtimeEmitterIndex) const {
  const EmitterRuntime& rt = emitterStates_[runtimeEmitterIndex];
  return rt.isSubEmitter ? effect_.subEmitters[rt.sourceIndex] : effect_.emitters[rt.sourceIndex];
}

void ParticleSystem::play() {
  playing_ = true;
  paused_ = false;
  for (std::size_t i = 0; i < emitterStates_.size(); ++i) {
    EmitterRuntime& rt = emitterStates_[i];
    if (!rt.isSubEmitter) {
      const EmitterDescription& desc = emitterDescription(i);
      if (desc.loop || rt.cycleTime < desc.duration) {
        rt.emitting = true;
      }
    }
  }
}

void ParticleSystem::pause() {
  paused_ = true;
}

void ParticleSystem::stop(bool clearParticles) {
  playing_ = false;
  paused_ = false;
  for (EmitterRuntime& rt : emitterStates_) {
    rt.emitting = false;
    if (clearParticles) {
      rt.liveCount = 0;
    }
  }
  if (clearParticles) {
    particles_.clear();
    trails_.clear();
  }
}

void ParticleSystem::restart(std::optional<std::uint64_t> seedOverride) {
  initializeEmitters(seedOverride);
  play();
}

void ParticleSystem::setEmitterTransform(const Transform2d& worldFromEmitter) {
  if (!hasPreviousTransform_) {
    previousEmitterWorldPosition_ = worldFromEmitter.translation();
    hasPreviousTransform_ = true;
  }
  worldFromEmitter_ = worldFromEmitter;
}

double ParticleSystem::emitterScaleFactor() const {
  const double sx = std::hypot(worldFromEmitter_.data[0], worldFromEmitter_.data[1]);
  const double sy = std::hypot(worldFromEmitter_.data[2], worldFromEmitter_.data[3]);
  return (sx + sy) * 0.5;
}

std::optional<std::size_t> ParticleSystem::resolveSubEmitterIndex(
    const SubEmitterEntry& entry) const {
  const std::size_t rootCount = effect_.emitters.size();
  if (entry.emitterIndex.has_value() && *entry.emitterIndex < effect_.subEmitters.size()) {
    return rootCount + *entry.emitterIndex;
  }
  if (!entry.emitterName.empty()) {
    for (std::size_t i = 0; i < effect_.subEmitters.size(); ++i) {
      if (effect_.subEmitters[i].name == entry.emitterName) {
        return rootCount + i;
      }
    }
  }
  return std::nullopt;
}

void ParticleSystem::emit(std::uint32_t count, std::size_t runtimeEmitterIndex) {
  if (runtimeEmitterIndex >= emitterStates_.size() || count == 0) {
    return;
  }
  std::vector<PendingSubSpawn> pendingSubs;
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t before = particles_.size();
    emitOneParticle(runtimeEmitterIndex, nullptr);
    if (particles_.size() > before) {
      queueSubEmitters(particles_.back(), SubEmitterTrigger::Birth, pendingSubs);
    }
  }
  std::size_t cursor = 0;
  while (cursor < pendingSubs.size()) {
    const PendingSubSpawn spawn = pendingSubs[cursor++];
    for (std::uint32_t i = 0; i < spawn.count; ++i) {
      const std::size_t before = particles_.size();
      emitOneParticle(spawn.runtimeEmitterIndex, &spawn);
      if (particles_.size() > before) {
        queueSubEmitters(particles_.back(), SubEmitterTrigger::Birth, pendingSubs);
      }
    }
  }
}

void ParticleSystem::emitOneParticle(std::size_t runtimeEmitterIndex,
                                     const PendingSubSpawn* subSpawn) {
  EmitterRuntime& rt = emitterStates_[runtimeEmitterIndex];
  const EmitterDescription& desc = emitterDescription(runtimeEmitterIndex);
  if (rt.liveCount >= desc.maxParticles ||
      particles_.size() >= ParticleLimits::kMaxTotalParticles) {
    return;
  }

  const double cycleNorm =
      desc.duration > 0.0 ? std::clamp(rt.cycleTime / desc.duration, 0.0, 1.0) : 0.0;
  const double lifetime =
      std::max(1e-4, desc.startLifetime.evaluate(cycleNorm, rt.rng.nextDouble()));
  const double speed = desc.startSpeed.evaluate(cycleNorm, rt.rng.nextDouble());
  double size = std::max(0.0, desc.startSize.evaluate(cycleNorm, rt.rng.nextDouble()));
  double rotation = desc.startRotation.evaluate(cycleNorm, rt.rng.nextDouble());
  ParticleColor startColor = desc.startColor.evaluate(cycleNorm, rt.rng.nextDouble());
  const double gravMod = desc.gravityModifier.evaluate(cycleNorm, rt.rng.nextDouble());

  Vector2d localPos;
  Vector2d localDir;
  SampleEmissionShape(desc.shape, rt.rng, localPos, localDir);

  Vector2d pos = localPos;
  Vector2d vel = localDir * speed;

  if (subSpawn != nullptr) {
    if (subSpawn->inheritPosition) {
      pos = subSpawn->position + localPos;
    }
    if (subSpawn->inheritColor) {
      startColor = ParticleColor::Multiply(startColor, subSpawn->inheritedColor);
    }
    if (subSpawn->inheritSize) {
      size *= subSpawn->inheritedSize;
    }
  } else if (desc.space == SimulationSpace::World) {
    pos = worldFromEmitter_.transformPosition(localPos);
    vel = worldFromEmitter_.transformVector(vel);
    if (desc.scalingMode != ScalingMode::Shape) {
      size *= emitterScaleFactor();
    }
  }

  if (desc.shape.alignToDirection && vel.lengthSquared() > 1e-12) {
    rotation = std::atan2(vel.y, vel.x);
  }

  ParticleInstance p;
  p.id = nextParticleId_++;
  p.emitterIndex = runtimeEmitterIndex;
  p.subEmitterDepth = subSpawn != nullptr ? subSpawn->depth : 0;
  p.position = pos;
  p.velocity = vel;
  p.age = 0.0;
  p.lifetime = lifetime;
  p.baseSize = size;
  p.curveLerp = rt.rng.nextDouble();
  p.gravityMultiplier = gravMod;
  p.baseRotation = rotation;
  p.rotation = rotation;
  p.startColor = startColor;

  const double sizeMul =
      desc.sizeOverLifetime.enabled ? desc.sizeOverLifetime.curve.evaluate(0.0, p.curveLerp) : 1.0;
  p.size = std::max(0.0, p.baseSize * sizeMul);

  p.color = desc.colorOverLifetime.enabled
                ? ParticleColor::Multiply(
                      p.startColor, desc.colorOverLifetime.gradient.evaluate(0.0, p.curveLerp))
                : p.startColor;

  if (desc.textureSheet.enabled) {
    const std::uint32_t totalTiles = desc.textureSheet.tilesX * desc.textureSheet.tilesY;
    const double startFrac = desc.textureSheet.startFrame.evaluate(0.0, p.curveLerp);
    const double frameFrac = desc.textureSheet.frameOverTime.evaluate(0.0, p.curveLerp);
    const double combined =
        std::fmod(std::max(0.0, startFrac + frameFrac * desc.textureSheet.cycles), 1.0);
    p.textureFrame =
        totalTiles > 0
            ? std::min(totalTiles - 1,
                       static_cast<std::uint32_t>(std::floor(combined * totalTiles + 1e-9)))
            : 0;
  }

  if (desc.trails.enabled && desc.trails.maxPointsPerParticle > 0 &&
      rt.rng.nextDouble() <= desc.trails.ratio) {
    p.hasTrail = true;
    ParticleTrail trail;
    trail.particleId = p.id;
    trail.emitterIndex = runtimeEmitterIndex;
    trail.baseWidth = p.size;
    trail.particleColor = p.color;
    trail.particleNormalizedAge = 0.0;
    trail.curveLerp = p.curveLerp;
    trail.particleAlive = true;
    const double trailLife =
        std::max(1e-3, desc.trails.lifetime.evaluate(0.0, p.curveLerp) * p.lifetime);
    trail.points.push_back(
        TrailVertex{.position = p.position, .age = 0.0, .maxLifetime = trailLife});
    trails_.push_back(std::move(trail));
  }

  particles_.push_back(p);
  ++rt.liveCount;
}

void ParticleSystem::queueSubEmitters(const ParticleInstance& parent, SubEmitterTrigger trigger,
                                      std::vector<PendingSubSpawn>& queue) {
  const EmitterDescription& desc = emitterDescription(parent.emitterIndex);
  if (desc.subEmitters.empty() || parent.subEmitterDepth >= ParticleLimits::kMaxSubEmitterDepth) {
    return;
  }
  EmitterRuntime& parentRt = emitterStates_[parent.emitterIndex];
  for (const SubEmitterEntry& entry : desc.subEmitters) {
    if (entry.trigger != trigger) {
      continue;
    }
    const std::optional<std::size_t> targetIdx = resolveSubEmitterIndex(entry);
    if (!targetIdx.has_value()) {
      continue;
    }
    if (entry.emitProbability < 1.0 && parentRt.rng.nextDouble() > entry.emitProbability) {
      continue;
    }
    PendingSubSpawn spawn;
    spawn.runtimeEmitterIndex = *targetIdx;
    spawn.position = particleWorldPosition(parent);
    spawn.inheritedColor = parent.color;
    spawn.inheritedSize = parent.size;
    spawn.inheritPosition = entry.inheritPosition;
    spawn.inheritColor = entry.inheritColor;
    spawn.inheritSize = entry.inheritSize;
    spawn.count = entry.emitCount;
    spawn.depth = parent.subEmitterDepth + 1;
    queue.push_back(spawn);
  }
}

void ParticleSystem::updateEmitterEmission(std::size_t idx, double dt, double emitterDisplacement) {
  EmitterRuntime& rt = emitterStates_[idx];
  const EmitterDescription& desc = emitterDescription(idx);
  if (rt.isSubEmitter || !rt.emitting || !desc.emission.enabled) {
    return;
  }

  const double scaledDt = dt * desc.simulationSpeed;
  if (scaledDt <= 0.0) {
    return;
  }

  if (rt.delayRemaining > 0.0) {
    if (scaledDt < rt.delayRemaining) {
      rt.delayRemaining -= scaledDt;
      return;
    }
    const double leftover = scaledDt - rt.delayRemaining;
    rt.delayRemaining = 0.0;
    if (leftover <= 0.0) {
      return;
    }
    updateEmitterEmission(idx, leftover / std::max(desc.simulationSpeed, 1e-9),
                          emitterDisplacement);
    return;
  }

  const double prevTime = rt.cycleTime;
  const double nextTime = prevTime + scaledDt;
  const double cycleNorm =
      desc.duration > 0.0 ? std::clamp(prevTime / desc.duration, 0.0, 1.0) : 0.0;

  std::uint32_t toEmit = 0;

  const double rateTime = std::max(0.0, desc.emission.rateOverTime.evaluate(cycleNorm, 0.5));
  rt.rateAccumulator += rateTime * scaledDt;
  if (rt.rateAccumulator >= 1.0) {
    const auto whole = static_cast<std::uint32_t>(std::floor(rt.rateAccumulator));
    rt.rateAccumulator -= static_cast<double>(whole);
    toEmit += whole;
  }

  if (emitterDisplacement > 0.0) {
    const double rateDist = std::max(0.0, desc.emission.rateOverDistance.evaluate(cycleNorm, 0.5));
    rt.distanceAccumulator += rateDist * emitterDisplacement;
    if (rt.distanceAccumulator >= 1.0) {
      const auto whole = static_cast<std::uint32_t>(std::floor(rt.distanceAccumulator));
      rt.distanceAccumulator -= static_cast<double>(whole);
      toEmit += whole;
    }
  }

  for (std::size_t b = 0; b < desc.emission.bursts.size(); ++b) {
    const Burst& burst = desc.emission.bursts[b];
    BurstState& state = rt.burstStates[b];
    while (burst.cycles == 0 || state.cyclesFired < burst.cycles) {
      const double fireTime =
          burst.time + static_cast<double>(state.cyclesFired) * std::max(burst.interval, 1e-4);
      if (fireTime > desc.duration + 1e-9) {
        break;
      }
      const bool due = (state.cyclesFired == 0 && prevTime == 0.0 && fireTime == 0.0) ||
                       (fireTime <= nextTime + 1e-12);
      if (!due) {
        break;
      }
      ++state.cyclesFired;
      if (burst.probability >= 1.0 || rt.rng.nextDouble() <= burst.probability) {
        toEmit += rt.rng.rangeUint32(burst.minCount, burst.maxCount);
      }
      if (burst.interval <= 0.0 && burst.cycles == 0) {
        break;
      }
    }
  }

  if (toEmit > 0) {
    emit(toEmit, idx);
  }

  rt.cycleTime = nextTime;
  if (rt.cycleTime >= desc.duration) {
    if (desc.loop) {
      rt.cycleTime = std::fmod(rt.cycleTime, desc.duration);
      for (BurstState& state : rt.burstStates) {
        state.cyclesFired = 0;
      }
    } else {
      rt.cycleTime = desc.duration;
      rt.emitting = false;
    }
  }
}

void ParticleSystem::updateParticles(double dt, std::vector<PendingSubSpawn>& subSpawns) {
  std::size_t writeIndex = 0;
  for (std::size_t i = 0; i < particles_.size(); ++i) {
    ParticleInstance& p = particles_[i];
    const EmitterDescription& desc = emitterDescription(p.emitterIndex);
    const double scaledDt = dt * desc.simulationSpeed;
    p.age += scaledDt;

    if (p.age >= p.lifetime) {
      queueSubEmitters(p, SubEmitterTrigger::Death, subSpawns);
      if (emitterStates_[p.emitterIndex].liveCount > 0) {
        --emitterStates_[p.emitterIndex].liveCount;
      }
      if (p.hasTrail) {
        const auto trailIt = std::lower_bound(
            trails_.begin(), trails_.end(), p.id,
            [](const ParticleTrail& trail, std::uint64_t id) { return trail.particleId < id; });
        if (trailIt != trails_.end() && trailIt->particleId == p.id) {
          trailIt->particleAlive = false;
          if (desc.trails.dieWithParticles) {
            trailIt->points.clear();
          }
        }
      }
      continue;
    }

    const double normAge = p.normalizedAge();

    p.velocity += desc.gravity * (p.gravityMultiplier * scaledDt);

    Vector2d extraVelocity = Vector2d::Zero();
    if (desc.velocityOverLifetime.enabled) {
      Vector2d vol(desc.velocityOverLifetime.x.evaluate(normAge, p.curveLerp),
                   desc.velocityOverLifetime.y.evaluate(normAge, p.curveLerp));
      if (desc.velocityOverLifetime.space == SimulationSpace::Local &&
          desc.space == SimulationSpace::World) {
        vol = worldFromEmitter_.transformVector(vol);
      }
      extraVelocity += vol;

      const double radialSpeed = desc.velocityOverLifetime.radial.evaluate(normAge, p.curveLerp);
      if (radialSpeed != 0.0) {
        const Vector2d origin = desc.space == SimulationSpace::World
                                    ? worldFromEmitter_.translation()
                                    : Vector2d::Zero();
        const Vector2d offset = p.position - origin;
        const double dist = offset.length();
        if (dist > 1e-9) {
          extraVelocity += (offset / dist) * radialSpeed;
        }
      }
    }

    if (desc.limitVelocityOverLifetime.enabled) {
      const double maxSpeed =
          std::max(0.0, desc.limitVelocityOverLifetime.limit.evaluate(normAge, p.curveLerp));
      const double speed = p.velocity.length();
      if (speed > maxSpeed && speed > 1e-9) {
        const double dampen = std::clamp(desc.limitVelocityOverLifetime.dampen, 0.0, 1.0);
        const double factor = dampen >= 1.0 ? 1.0 : (1.0 - std::pow(1.0 - dampen, scaledDt * 60.0));
        const double newSpeed = speed - (speed - maxSpeed) * factor;
        p.velocity = p.velocity * (newSpeed / speed);
      }
    }

    Vector2d noiseOffset = Vector2d::Zero();
    double noiseRot = 0.0;
    double noiseSize = 0.0;
    if (desc.noise.enabled) {
      const double strength = desc.noise.strength.evaluate(normAge, p.curveLerp);
      const double nx = p.position.x * desc.noise.frequency + elapsedTime_ * desc.noise.scrollSpeed;
      const double ny = p.position.y * desc.noise.frequency + elapsedTime_ * desc.noise.scrollSpeed;
      const double sx = FractalNoise2D(nx, ny, desc.noise.octaves, desc.seed ^ 0xA5A5A5A5ULL);
      const double sy =
          FractalNoise2D(nx + 37.1, ny + 91.7, desc.noise.octaves, desc.seed ^ 0x5A5A5A5AULL);
      noiseOffset = Vector2d(sx, sy) * (strength * desc.noise.positionAmount * scaledDt);
      noiseRot = sx * strength * desc.noise.rotationAmount;
      noiseSize = sy * strength * desc.noise.sizeAmount;
    }

    p.position += (p.velocity + extraVelocity) * scaledDt + noiseOffset;

    if (desc.rotationOverLifetime.enabled) {
      const double omega = desc.rotationOverLifetime.angularVelocity.evaluate(normAge, p.curveLerp);
      p.baseRotation += omega * scaledDt;
    }
    p.rotation = p.baseRotation + noiseRot;

    const double sizeMul = desc.sizeOverLifetime.enabled
                               ? desc.sizeOverLifetime.curve.evaluate(normAge, p.curveLerp)
                               : 1.0;
    p.size = std::max(0.0, p.baseSize * sizeMul + noiseSize);

    p.color = desc.colorOverLifetime.enabled
                  ? ParticleColor::Multiply(p.startColor, desc.colorOverLifetime.gradient.evaluate(
                                                              normAge, p.curveLerp))
                  : p.startColor;

    if (desc.textureSheet.enabled) {
      const std::uint32_t totalTiles = desc.textureSheet.tilesX * desc.textureSheet.tilesY;
      if (totalTiles > 0) {
        const double startFrac = desc.textureSheet.startFrame.evaluate(normAge, p.curveLerp);
        const double frameFrac = desc.textureSheet.frameOverTime.evaluate(normAge, p.curveLerp);
        const double raw = startFrac + frameFrac * desc.textureSheet.cycles;
        const double wrapped = raw - std::floor(raw);
        p.textureFrame = std::min(
            totalTiles - 1, static_cast<std::uint32_t>(std::floor(wrapped * totalTiles + 1e-9)));
      }
    }

    if (p.hasTrail) {
      const auto trailIt = std::lower_bound(
          trails_.begin(), trails_.end(), p.id,
          [](const ParticleTrail& trail, std::uint64_t id) { return trail.particleId < id; });
      if (trailIt != trails_.end() && trailIt->particleId == p.id) {
        ParticleTrail& trail = *trailIt;
        trail.baseWidth = p.size;
        trail.particleColor = p.color;
        trail.particleNormalizedAge = normAge;
        const double minDist = desc.trails.minVertexDistance;
        const bool needVertex =
            trail.points.empty() ||
            (p.position - trail.points.back().position).lengthSquared() >= minDist * minDist;
        if (needVertex) {
          const double trailLife =
              std::max(1e-3, desc.trails.lifetime.evaluate(normAge, p.curveLerp) * p.lifetime);
          trail.points.push_back(
              TrailVertex{.position = p.position, .age = 0.0, .maxLifetime = trailLife});
          if (trail.points.size() > desc.trails.maxPointsPerParticle) {
            trail.points.erase(trail.points.begin());
          }
        }
      }
    }

    if (writeIndex != i) {
      particles_[writeIndex] = p;
    }
    ++writeIndex;
  }
  particles_.resize(writeIndex);
}

void ParticleSystem::updateTrails(double dt) {
  std::size_t writeIndex = 0;
  for (std::size_t i = 0; i < trails_.size(); ++i) {
    ParticleTrail& trail = trails_[i];
    const EmitterDescription& desc = emitterDescription(trail.emitterIndex);
    const double scaledDt = dt * desc.simulationSpeed;
    std::size_t ptWrite = 0;
    for (std::size_t j = 0; j < trail.points.size(); ++j) {
      trail.points[j].age += scaledDt;
      if (trail.points[j].age < trail.points[j].maxLifetime) {
        if (ptWrite != j) {
          trail.points[ptWrite] = trail.points[j];
        }
        ++ptWrite;
      }
    }
    trail.points.resize(ptWrite);

    if (trail.particleAlive || !trail.points.empty()) {
      if (writeIndex != i) {
        trails_[writeIndex] = std::move(trail);
      }
      ++writeIndex;
    }
  }
  trails_.resize(writeIndex);
}

void ParticleSystem::step(double dtSeconds) {
  if (!std::isfinite(dtSeconds) || dtSeconds <= 0.0 || paused_) {
    return;
  }

  const Vector2d currentWorldPos = worldFromEmitter_.translation();
  const double displacement =
      hasPreviousTransform_ ? (currentWorldPos - previousEmitterWorldPosition_).length() : 0.0;
  previousEmitterWorldPosition_ = currentWorldPos;
  hasPreviousTransform_ = true;

  std::vector<PendingSubSpawn> pendingSubSpawns;
  updateParticles(dtSeconds, pendingSubSpawns);
  updateTrails(dtSeconds);

  if (playing_) {
    for (std::size_t i = 0; i < emitterStates_.size(); ++i) {
      updateEmitterEmission(i, dtSeconds, displacement);
    }
  }

  std::size_t cursor = 0;
  while (cursor < pendingSubSpawns.size()) {
    const PendingSubSpawn spawn = pendingSubSpawns[cursor++];
    for (std::uint32_t c = 0; c < spawn.count; ++c) {
      const std::size_t before = particles_.size();
      emitOneParticle(spawn.runtimeEmitterIndex, &spawn);
      if (particles_.size() > before) {
        queueSubEmitters(particles_.back(), SubEmitterTrigger::Birth, pendingSubSpawns);
      }
    }
  }

  elapsedTime_ += dtSeconds;
}

std::uint32_t ParticleSystem::stepFixed(double elapsedSeconds, double fixedDt) {
  if (!std::isfinite(elapsedSeconds) || elapsedSeconds <= 0.0 || !std::isfinite(fixedDt) ||
      fixedDt <= 0.0 || paused_) {
    return 0;
  }
  fixedAccumulator_ += elapsedSeconds;
  std::uint32_t steps = 0;
  while (fixedAccumulator_ + 1e-12 >= fixedDt) {
    step(fixedDt);
    fixedAccumulator_ = std::max(0.0, fixedAccumulator_ - fixedDt);
    ++steps;
  }
  return steps;
}

std::size_t ParticleSystem::activeParticleCount(std::size_t runtimeEmitterIndex) const {
  return runtimeEmitterIndex < emitterStates_.size() ? emitterStates_[runtimeEmitterIndex].liveCount
                                                     : 0;
}

bool ParticleSystem::isAlive() const {
  if (!particles_.empty() || !trails_.empty()) {
    return true;
  }
  if (!playing_) {
    return false;
  }
  for (const EmitterRuntime& rt : emitterStates_) {
    if (!rt.isSubEmitter && rt.emitting) {
      return true;
    }
  }
  return false;
}

Vector2d ParticleSystem::particleWorldPosition(const ParticleInstance& particle) const {
  const EmitterDescription& desc = emitterDescription(particle.emitterIndex);
  if (desc.space == SimulationSpace::Local) {
    return worldFromEmitter_.transformPosition(particle.position);
  }
  return particle.position;
}

Vector2d ParticleSystem::particleWorldVelocity(const ParticleInstance& particle) const {
  const EmitterDescription& desc = emitterDescription(particle.emitterIndex);
  if (desc.space == SimulationSpace::Local) {
    return worldFromEmitter_.transformVector(particle.velocity);
  }
  return particle.velocity;
}

double ParticleSystem::particleWorldSize(const ParticleInstance& particle) const {
  const EmitterDescription& desc = emitterDescription(particle.emitterIndex);
  if (desc.space == SimulationSpace::Local && desc.scalingMode != ScalingMode::Shape) {
    return particle.size * emitterScaleFactor();
  }
  return particle.size;
}

std::uint64_t ParticleSystem::stateHash() const {
  std::uint64_t hash = 0xCBF29CE484222325ULL;
  HashUint64Value(hash, particles_.size());
  for (const ParticleInstance& p : particles_) {
    HashUint64Value(hash, p.emitterIndex);
    HashUint64Value(hash, p.textureFrame);
    HashDouble(hash, p.position.x);
    HashDouble(hash, p.position.y);
    HashDouble(hash, p.velocity.x);
    HashDouble(hash, p.velocity.y);
    HashDouble(hash, p.age);
    HashDouble(hash, p.size);
    HashDouble(hash, p.rotation);
    HashDouble(hash, p.color.r);
    HashDouble(hash, p.color.g);
    HashDouble(hash, p.color.b);
    HashDouble(hash, p.color.a);
  }
  HashUint64Value(hash, trails_.size());
  for (const ParticleTrail& trail : trails_) {
    HashUint64Value(hash, trail.points.size());
    for (const TrailVertex& v : trail.points) {
      HashDouble(hash, v.position.x);
      HashDouble(hash, v.position.y);
    }
  }
  return hash;
}

}  // namespace donner::engine
