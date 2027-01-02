#pragma once
/// @file

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/Expected.h"
#include "donner/base/Path.h"
#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/engine/physics2d/PhysicsTypes.h"

namespace donner::engine {

/**
 * Deterministic 2D rigid-body physics world backed by Box2D v3.
 *
 * All public types are self-contained Donner engine types; no Box2D types appear in the public
 * interface. Bodies, shapes, chains, query results, events, hashes, and snapshots follow a
 * deterministic monotonic-ID order.
 */
class PhysicsWorld2D {
public:
  /**
   * Construct a new physics world with the given configuration.
   *
   * Invalid numeric parameters in \p config are clamped to safe defaults; call \ref Create for
   * strict validation with explicit error returns.
   *
   * @param config World simulation configuration.
   */
  explicit PhysicsWorld2D(const PhysicsWorldConfig& config = {});

  /**
   * Strictly validate \p config and construct a new physics world.
   *
   * @param config World simulation configuration.
   * @return Constructed world, or \ref PhysicsError::InvalidArgument if any parameter is invalid.
   */
  static Expected<PhysicsWorld2D, PhysicsError> Create(const PhysicsWorldConfig& config = {});

  /// Destructor.
  ~PhysicsWorld2D();

  /// Move constructor.
  PhysicsWorld2D(PhysicsWorld2D&& other) noexcept;
  /// Move assignment operator.
  PhysicsWorld2D& operator=(PhysicsWorld2D&& other) noexcept;

  PhysicsWorld2D(const PhysicsWorld2D&) = delete;
  PhysicsWorld2D& operator=(const PhysicsWorld2D&) = delete;

  /// @name World configuration & stepping
  /// @{

  /// Returns the current world configuration.
  [[nodiscard]] const PhysicsWorldConfig& config() const UTILS_LIFETIME_BOUND;

  /// Sets the world gravity acceleration vector in m/s^2.
  Expected<void, PhysicsError> setGravity(Vector2d gravity);

  /// Returns the world gravity vector in m/s^2.
  [[nodiscard]] Vector2d gravity() const;

  /// Sets the minimum approach speed (m/s) that triggers \ref ContactHitEvent.
  Expected<void, PhysicsError> setHitEventThreshold(double speedThreshold);

  /// Executes a single fixed simulation step and refreshes the per-step event buffers.
  ///
  /// @param timeStep Step duration in seconds; if <= 0, uses \ref
  /// PhysicsWorldConfig::fixedTimeStep.
  void step(double timeStep = -1.0);

  /**
   * Accumulate variable frame delta time and run zero or more fixed steps.
   *
   * Events from all executed steps during this call are retained in deterministic step order.
   *
   * @param frameDeltaSeconds Elapsed frame time in seconds (negative or non-finite values are
   *   ignored).
   * @param maxSubSteps Maximum fixed steps executed in one call to prevent spiral-of-death stalls.
   * @return Number of fixed steps executed.
   */
  int32_t advance(double frameDeltaSeconds, int32_t maxSubSteps = 8);

  /// Number of fixed simulation steps executed since creation or last restore.
  [[nodiscard]] uint64_t stepCount() const;

  /// Remaining unconsumed time in the fixed-step accumulator (seconds).
  [[nodiscard]] double accumulator() const;

  /// @}

  /// @name Bodies
  /// @{

  /// Create a rigid body from \p desc.
  Expected<BodyId, PhysicsError> createBody(const BodyDesc& desc);

  /// Destroy a rigid body and all shapes and chains attached to it.
  bool destroyBody(BodyId id);

  /// Returns true if \p id refers to a live body in this world.
  [[nodiscard]] bool isBodyValid(BodyId id) const;

  /// Returns all live body identifiers in ascending deterministic order.
  [[nodiscard]] std::vector<BodyId> bodies() const;

  /// Returns the number of live bodies in this world.
  [[nodiscard]] std::size_t bodyCount() const;

  /// Returns the current runtime state of \p id, or \c std::nullopt if invalid.
  [[nodiscard]] std::optional<BodyState> bodyState(BodyId id) const;

  /// Teleport \p id to \p position (meters) and \p angle (radians).
  Expected<void, PhysicsError> setBodyTransform(BodyId id, Vector2d position, double angle);

  /// Set linear velocity of \p id in m/s.
  Expected<void, PhysicsError> setLinearVelocity(BodyId id, Vector2d velocity);

  /// Set angular velocity of \p id in rad/s.
  Expected<void, PhysicsError> setAngularVelocity(BodyId id, double angularVelocity);

  /// Enable or disable bullet continuous collision detection for \p id.
  Expected<void, PhysicsError> setBodyBullet(BodyId id, bool isBullet);

  /// Enable or disable \p id in the simulation.
  Expected<void, PhysicsError> setBodyEnabled(BodyId id, bool enabled);

  /// Override the mass (weight) in kg and optional rotational inertia (kg*m^2) of a dynamic body.
  Expected<void, PhysicsError> setBodyMass(BodyId id, double mass,
                                           std::optional<double> inertia = std::nullopt);

  /// Apply a continuous force (N) at a world-space point, inducing torque if off-center.
  Expected<void, PhysicsError> applyForce(BodyId id, Vector2d force, Vector2d worldPoint,
                                          bool wake = true);

  /// Apply a continuous force (N) at the body's center of mass.
  Expected<void, PhysicsError> applyForceToCenter(BodyId id, Vector2d force, bool wake = true);

  /// Apply an instantaneous linear impulse (N*s) at a world-space point, inducing angular velocity
  /// if applied off-center.
  Expected<void, PhysicsError> applyImpulse(BodyId id, Vector2d impulse, Vector2d worldPoint,
                                            bool wake = true);

  /// Apply an instantaneous linear impulse (N*s) at the body's center of mass.
  Expected<void, PhysicsError> applyImpulseToCenter(BodyId id, Vector2d impulse, bool wake = true);

  /// Apply an instantaneous angular impulse (kg*m^2/s).
  Expected<void, PhysicsError> applyAngularImpulse(BodyId id, double impulse, bool wake = true);

  /// @}

  /// @name Shapes & Chains
  /// @{

  /// Attach a circle shape to \p bodyId.
  Expected<ShapeId, PhysicsError> addCircle(BodyId bodyId, const CircleShape& circle,
                                            const ShapeDesc& desc = {});

  /// Attach a box shape to \p bodyId.
  Expected<ShapeId, PhysicsError> addBox(BodyId bodyId, const BoxShape& box,
                                         const ShapeDesc& desc = {});

  /// Attach a capsule shape to \p bodyId.
  Expected<ShapeId, PhysicsError> addCapsule(BodyId bodyId, const CapsuleShape& capsule,
                                             const ShapeDesc& desc = {});

  /// Attach a convex polygon shape to \p bodyId.
  Expected<ShapeId, PhysicsError> addPolygon(BodyId bodyId, const PolygonShape& polygon,
                                             const ShapeDesc& desc = {});

  /// Attach a polygonal chain to \p bodyId.
  Expected<ChainId, PhysicsError> addChain(BodyId bodyId, const ChainDesc& chain);

  /**
   * Flatten an SVG \ref donner::Path with \p flattenTolerance and attach one chain per valid
   * subpath to \p bodyId.
   *
   * @param bodyId Owning body (typically static).
   * @param path Input SVG path (may contain curves and multiple subpaths).
   * @param flattenTolerance Positive finite curve-flattening tolerance in path coordinate units.
   * @param options Material, filter, winding, and sensor options for generated chains.
   * @return Created chain identifiers in subpath order, or an error if inputs are invalid.
   */
  Expected<std::vector<ChainId>, PhysicsError> addChainsFromPath(
      BodyId bodyId, const Path& path, double flattenTolerance,
      const ChainFromPathOptions& options = {});

  /// Destroy an individual shape.
  bool destroyShape(ShapeId id);

  /// Destroy a chain.
  bool destroyChain(ChainId id);

  /// Returns true if \p id refers to a live shape.
  [[nodiscard]] bool isShapeValid(ShapeId id) const;

  /// Returns true if \p id refers to a live chain.
  [[nodiscard]] bool isChainValid(ChainId id) const;

  /// Update collision filter on a live shape.
  Expected<void, PhysicsError> setShapeFilter(ShapeId id, const CollisionFilter& filter);

  /// Update friction coefficient on a live shape.
  Expected<void, PhysicsError> setShapeFriction(ShapeId id, double friction);

  /// Update restitution (bounciness) on a live shape.
  Expected<void, PhysicsError> setShapeRestitution(ShapeId id, double restitution);

  /// Update density on a live shape and optionally recompute body mass.
  Expected<void, PhysicsError> setShapeDensity(ShapeId id, double density,
                                               bool updateBodyMass = true);

  /// @}

  /// @name Step events
  /// @{

  /// Contact begin events from the most recent \ref step or \ref advance call, in deterministic
  /// order.
  [[nodiscard]] std::span<const ContactBeginEvent> contactBeginEvents() const UTILS_LIFETIME_BOUND;

  /// Contact end events from the most recent \ref step or \ref advance call, in deterministic
  /// order.
  [[nodiscard]] std::span<const ContactEndEvent> contactEndEvents() const UTILS_LIFETIME_BOUND;

  /// High-speed contact hit events from the most recent \ref step or \ref advance call, in
  /// deterministic order.
  [[nodiscard]] std::span<const ContactHitEvent> contactHitEvents() const UTILS_LIFETIME_BOUND;

  /// Sensor overlap begin events from the most recent \ref step or \ref advance call, in
  /// deterministic order.
  [[nodiscard]] std::span<const SensorBeginEvent> sensorBeginEvents() const UTILS_LIFETIME_BOUND;

  /// Sensor overlap end events from the most recent \ref step or \ref advance call, in
  /// deterministic order.
  [[nodiscard]] std::span<const SensorEndEvent> sensorEndEvents() const UTILS_LIFETIME_BOUND;

  /// @}

  /// @name Spatial queries
  /// @{

  /// Cast a ray from \p origin along \p translation and return the closest matching hit.
  [[nodiscard]] std::optional<RayCastHit> rayCastClosest(Vector2d origin, Vector2d translation,
                                                         const QueryFilter& filter = {}) const;

  /// Cast a ray from \p origin along \p translation and return all hits sorted by fraction and ID.
  [[nodiscard]] std::vector<RayCastHit> rayCastAll(Vector2d origin, Vector2d translation,
                                                   const QueryFilter& filter = {}) const;

  /// Sweep a world-space circle along \p translation and return the closest hit.
  [[nodiscard]] std::optional<ShapeCastHit> castCircleClosest(const CircleShape& worldCircle,
                                                              Vector2d translation,
                                                              const QueryFilter& filter = {}) const;

  /// Sweep a world-space capsule along \p translation and return the closest hit.
  [[nodiscard]] std::optional<ShapeCastHit> castCapsuleClosest(
      const CapsuleShape& worldCapsule, Vector2d translation, const QueryFilter& filter = {}) const;

  /// Sweep a world-space capsule along \p translation and return all hits sorted deterministically.
  [[nodiscard]] std::vector<ShapeCastHit> castCapsuleAll(const CapsuleShape& worldCapsule,
                                                         Vector2d translation,
                                                         const QueryFilter& filter = {}) const;

  /// Sweep a world-space box along \p translation and return the closest hit.
  [[nodiscard]] std::optional<ShapeCastHit> castBoxClosest(const BoxShape& worldBox,
                                                           Vector2d translation,
                                                           const QueryFilter& filter = {}) const;

  /// Find all shapes overlapping a world-space capsule, sorted by body and shape ID.
  [[nodiscard]] std::vector<BodyId> overlapCapsuleBodies(const CapsuleShape& worldCapsule,
                                                         const QueryFilter& filter = {}) const;

  /// Find all shapes overlapping an axis-aligned bounding box, sorted deterministically.
  [[nodiscard]] std::vector<ShapeId> overlapAABB(const Box2d& aabb,
                                                 const QueryFilter& filter = {}) const;

  /// @}

  /// @name Determinism, snapshots & debug inspection
  /// @{

  /// Compute a deterministic 64-bit FNV-1a hash of the complete world simulation state.
  [[nodiscard]] uint64_t stateHash() const;

  /// Capture a full deterministic snapshot of this world.
  [[nodiscard]] PhysicsSnapshot snapshot() const;

  /// Replace this world's state from a validated \ref PhysicsSnapshot.
  Expected<void, PhysicsError> restore(const PhysicsSnapshot& snapshot);

  /// Collect all live shapes in world space in deterministic order for debug rendering.
  [[nodiscard]] std::vector<DebugShapeRecord> collectDebugShapes() const;

  /// @}

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace donner::engine
