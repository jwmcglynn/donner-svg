#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/engine/particles/ParticleTypes.h"

namespace donner::engine {

/// Deterministic 64-bit pseudo-random number generator (SplitMix64).
class ParticleRng {
public:
  /// Seed the generator with \p seed.
  explicit ParticleRng(std::uint64_t seed = 1) : state_(seed == 0 ? 0x9E3779B97F4A7C15ULL : seed) {}

  /// Generate the next 64-bit unsigned integer.
  [[nodiscard]] std::uint64_t nextUint64();

  /// Generate a double uniformly distributed in `[0, 1)`.
  [[nodiscard]] double nextDouble();

  /// Generate a double uniformly distributed in `[minValue, maxValue]`.
  [[nodiscard]] double range(double minValue, double maxValue);

  /// Generate an integer uniformly distributed in `[minValue, maxValue]` (inclusive).
  [[nodiscard]] std::uint32_t rangeUint32(std::uint32_t minValue, std::uint32_t maxValue);

private:
  std::uint64_t state_;
};

/// Live simulated state of one particle.
struct ParticleInstance {
  Vector2d position = Vector2d::Zero();   ///< Position in the emitter's simulation space.
  Vector2d velocity = Vector2d::Zero();   ///< Velocity in the emitter's simulation space (units/s).
  double age = 0.0;                       ///< Elapsed age in seconds.
  double lifetime = 1.0;                  ///< Total lifetime in seconds.
  double baseSize = 1.0;                  ///< Initial scale multiplier sampled at spawn.
  double size = 1.0;                      ///< Current scale multiplier after over-lifetime curves.
  double rotation = 0.0;                  ///< Current rotation in radians.
  double baseRotation = 0.0;              ///< Accumulated rotation before noise modulation.
  ParticleColor startColor;               ///< Initial color sampled at spawn.
  ParticleColor color;                    ///< Current color after over-lifetime gradient.
  double curveLerp = 0.0;                 ///< Per-particle random factor in `[0, 1]`.
  double gravityMultiplier = 1.0;         ///< Per-particle gravity scale.
  std::uint32_t textureFrame = 0;         ///< Active texture-sheet tile index.
  std::size_t emitterIndex = 0;           ///< Runtime emitter index (root or sub-emitter).
  std::uint32_t subEmitterDepth = 0;      ///< Recursion depth of sub-emitter spawning.
  std::uint64_t id = 0;                   ///< Unique particle id within this system.
  bool hasTrail = false;                  ///< Whether this particle records a ribbon trail.

  /// Normalized age in `[0, 1]`.
  [[nodiscard]] double normalizedAge() const {
    return lifetime > 0.0 ? std::clamp(age / lifetime, 0.0, 1.0) : 1.0;
  }
};

/// One recorded point along a particle's ribbon trail.
struct TrailVertex {
  Vector2d position = Vector2d::Zero();  ///< Position in simulation space.
  double age = 0.0;                      ///< Vertex age in seconds.
  double maxLifetime = 0.5;              ///< Maximum vertex lifetime in seconds.
};

/// Active ribbon trail associated with a particle.
struct ParticleTrail {
  std::uint64_t particleId = 0;            ///< Owning particle id.
  std::size_t emitterIndex = 0;            ///< Runtime emitter index.
  double baseWidth = 1.0;                  ///< Owning particle's base size.
  ParticleColor particleColor;             ///< Owning particle's latest color.
  double particleNormalizedAge = 0.0;      ///< Owning particle's latest normalized age.
  double curveLerp = 0.0;                  ///< Owning particle's curve blend factor.
  bool particleAlive = true;               ///< Whether the owning particle is still alive.
  std::vector<TrailVertex> points;         ///< Ordered vertices from oldest (tail) to newest (head).
};

/// Deterministic, fixed-step particle system simulator.
class ParticleSystem {
public:
  /// Default fixed simulation timestep (60 Hz).
  static constexpr double kDefaultFixedTimestep = 1.0 / 60.0;

  /**
   * Create a validated particle system from an effect description.
   *
   * @param effect Validated effect description.
   * @return Constructed \ref ParticleSystem, or \ref ParticleError if validation fails.
   */
  [[nodiscard]] static Expected<ParticleSystem, ParticleError> Create(
      ParticleEffectDescription effect);

  /// Start or resume emission and simulation.
  void play();

  /// Pause simulation without clearing particles.
  void pause();

  /// Stop emitting new particles; optionally clear all live particles and trails.
  void stop(bool clearParticles = false);

  /**
   * Reset all emitter timers, particles, trails, and PRNG state.
   *
   * @param seedOverride Optional seed override applied to root emitters (each offset by index).
   */
  void restart(std::optional<std::uint64_t> seedOverride = std::nullopt);

  /**
   * Immediately spawn \p count particles from the emitter at \p runtimeEmitterIndex.
   *
   * @param count Number of particles to spawn (clamped to emitter and total limits).
   * @param runtimeEmitterIndex Emitter index (0-based into root emitters, then sub-emitters).
   */
  void emit(std::uint32_t count, std::size_t runtimeEmitterIndex = 0);

  /**
   * Set the emitter's world transform (`worldFromEmitter`).
   *
   * Used both to position world-space spawns and to measure displacement for `rateOverDistance`.
   *
   * @param worldFromEmitter Transform mapping emitter-local coordinates to world coordinates.
   */
  void setEmitterTransform(const Transform2d& worldFromEmitter);

  /// Current `worldFromEmitter` transform.
  [[nodiscard]] const Transform2d& worldFromEmitterTransform() const { return worldFromEmitter_; }

  /**
   * Advance the simulation by one exact step of \p dtSeconds.
   *
   * @param dtSeconds Step size in seconds. Non-positive or non-finite values are ignored.
   */
  void step(double dtSeconds);

  /**
   * Advance the simulation by \p elapsedSeconds using fixed steps of \p fixedDt.
   *
   * Any fractional remainder is accumulated across calls so callers with variable frame deltas
   * observe deterministic fixed-step trajectories.
   *
   * @param elapsedSeconds Elapsed wall time in seconds.
   * @param fixedDt Fixed step size in seconds (defaults to 1/60 s).
   * @return Number of fixed simulation steps executed.
   */
  std::uint32_t stepFixed(double elapsedSeconds, double fixedDt = kDefaultFixedTimestep);

  /// Effect description backing this system.
  [[nodiscard]] const ParticleEffectDescription& effect() const { return effect_; }

  /// Emitter description for \p runtimeEmitterIndex (root emitters followed by sub-emitters).
  [[nodiscard]] const EmitterDescription& emitterDescription(std::size_t runtimeEmitterIndex) const;

  /// Total runtime emitter count (root emitters + sub-emitters).
  [[nodiscard]] std::size_t totalEmitterCount() const { return emitterStates_.size(); }

  /// All currently live particles across all emitters.
  [[nodiscard]] std::span<const ParticleInstance> particles() const { return particles_; }

  /// All currently active ribbon trails.
  [[nodiscard]] std::span<const ParticleTrail> trails() const { return trails_; }

  /// Total number of currently live particles.
  [[nodiscard]] std::size_t activeParticleCount() const { return particles_.size(); }

  /// Number of live particles belonging to \p runtimeEmitterIndex.
  [[nodiscard]] std::size_t activeParticleCount(std::size_t runtimeEmitterIndex) const;

  /// Whether simulation is currently playing.
  [[nodiscard]] bool isPlaying() const { return playing_ && !paused_; }

  /// Whether the system is still emitting or has live particles or trails.
  [[nodiscard]] bool isAlive() const;

  /// Total simulated time elapsed since start/restart, in seconds.
  [[nodiscard]] double elapsedTime() const { return elapsedTime_; }

  /// Compute world-space position of \p particle.
  [[nodiscard]] Vector2d particleWorldPosition(const ParticleInstance& particle) const;

  /// Compute world-space velocity of \p particle.
  [[nodiscard]] Vector2d particleWorldVelocity(const ParticleInstance& particle) const;

  /// Compute world-space scale multiplier of \p particle.
  [[nodiscard]] double particleWorldSize(const ParticleInstance& particle) const;

  /// Compute a deterministic 64-bit FNV-1a hash of the live simulation state.
  [[nodiscard]] std::uint64_t stateHash() const;

private:
  struct BurstState {
    std::uint32_t cyclesFired = 0;
  };

  struct EmitterRuntime {
    bool isSubEmitter = false;
    std::size_t sourceIndex = 0;
    bool emitting = true;
    double delayRemaining = 0.0;
    double cycleTime = 0.0;
    double rateAccumulator = 0.0;
    double distanceAccumulator = 0.0;
    std::uint32_t liveCount = 0;
    ParticleRng rng;
    std::vector<BurstState> burstStates;
  };

  struct PendingSubSpawn {
    std::size_t runtimeEmitterIndex = 0;
    Vector2d position = Vector2d::Zero();
    ParticleColor inheritedColor;
    double inheritedSize = 1.0;
    bool inheritPosition = true;
    bool inheritColor = false;
    bool inheritSize = false;
    std::uint32_t count = 1;
    std::uint32_t depth = 0;
  };

  explicit ParticleSystem(ParticleEffectDescription effect);

  void initializeEmitters(std::optional<std::uint64_t> seedOverride);
  void emitOneParticle(std::size_t runtimeEmitterIndex, const PendingSubSpawn* subSpawn);
  void queueSubEmitters(const ParticleInstance& parent, SubEmitterTrigger trigger,
                        std::vector<PendingSubSpawn>& queue);
  void updateEmitterEmission(std::size_t idx, double dt, double emitterDisplacement);
  void updateParticles(double dt, std::vector<PendingSubSpawn>& subSpawns);
  void updateTrails(double dt);
  std::optional<std::size_t> resolveSubEmitterIndex(const SubEmitterEntry& entry) const;
  double emitterScaleFactor() const;

  ParticleEffectDescription effect_;
  std::vector<EmitterRuntime> emitterStates_;
  std::vector<ParticleInstance> particles_;
  std::vector<ParticleTrail> trails_;

  Transform2d worldFromEmitter_;
  Vector2d previousEmitterWorldPosition_ = Vector2d::Zero();
  bool hasPreviousTransform_ = false;

  bool playing_ = false;
  bool paused_ = false;
  double elapsedTime_ = 0.0;
  double fixedAccumulator_ = 0.0;
  std::uint64_t nextParticleId_ = 1;
};

}  // namespace donner::engine
