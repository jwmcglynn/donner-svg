#pragma once
/// @file

#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/Expected.h"
#include "donner/base/Vector2.h"

namespace donner::engine {

/// Safety bounds enforced on untrusted geometry and snapshot inputs before allocation.
struct PhysicsLimits {
  /// Maximum number of live bodies allowed in one world.
  static constexpr std::size_t kMaxBodies = 16384;
  /// Maximum number of shapes attached to a single body.
  static constexpr std::size_t kMaxShapesPerBody = 256;
  /// Maximum total shapes across one world.
  static constexpr std::size_t kMaxTotalShapes = 65536;
  /// Maximum vertices in a convex polygon shape.
  static constexpr std::size_t kMaxPolygonVertices = 8;
  /// Maximum points in a single chain shape.
  static constexpr std::size_t kMaxChainPoints = 16384;
  /// Maximum subpaths converted from a single SVG path.
  static constexpr std::size_t kMaxChainsPerPath = 1024;
  /// Maximum serialized snapshot payload size in bytes (32 MiB).
  static constexpr std::size_t kMaxSnapshotBytes = 32 * 1024 * 1024;
};

/// Error codes returned by physics world operations.
enum class PhysicsError : uint8_t {
  InvalidBody,      ///< Referenced body identifier does not exist.
  InvalidShape,     ///< Referenced shape identifier does not exist.
  InvalidChain,     ///< Referenced chain identifier does not exist.
  InvalidArgument,  ///< A numeric parameter was non-finite or out of range.
  InvalidGeometry,  ///< Shape or chain geometry is degenerate or non-convex.
  LimitExceeded,    ///< A world capacity or untrusted-input limit was exceeded.
  InvalidSnapshot,  ///< Snapshot data failed structural or bounds validation.
};

/// Ostream output operator for \ref PhysicsError.
inline std::ostream& operator<<(std::ostream& os, PhysicsError error) {
  switch (error) {
    case PhysicsError::InvalidBody: return os << "InvalidBody";
    case PhysicsError::InvalidShape: return os << "InvalidShape";
    case PhysicsError::InvalidChain: return os << "InvalidChain";
    case PhysicsError::InvalidArgument: return os << "InvalidArgument";
    case PhysicsError::InvalidGeometry: return os << "InvalidGeometry";
    case PhysicsError::LimitExceeded: return os << "LimitExceeded";
    case PhysicsError::InvalidSnapshot: return os << "InvalidSnapshot";
  }
  return os << "Unknown";
}

/// Opaque, deterministic handle to a rigid body in \ref PhysicsWorld2D.
struct BodyId {
  uint32_t value = 0;  ///< Monotonic handle value; zero denotes an invalid handle.

  /// Returns an invalid body handle.
  static constexpr BodyId Invalid() { return BodyId{0}; }

  /// Returns true if this handle refers to a non-zero body identifier.
  [[nodiscard]] constexpr bool isValid() const { return value != 0; }

  /// Three-way comparison.
  constexpr auto operator<=>(const BodyId&) const = default;
  /// Equality comparison.
  constexpr bool operator==(const BodyId&) const = default;

  /// Ostream output operator.
  friend std::ostream& operator<<(std::ostream& os, BodyId id) {
    return os << "BodyId(" << id.value << ")";
  }
};

/// Opaque, deterministic handle to a shape in \ref PhysicsWorld2D.
struct ShapeId {
  uint32_t value = 0;  ///< Monotonic handle value; zero denotes an invalid handle.

  /// Returns an invalid shape handle.
  static constexpr ShapeId Invalid() { return ShapeId{0}; }

  /// Returns true if this handle refers to a non-zero shape identifier.
  [[nodiscard]] constexpr bool isValid() const { return value != 0; }

  /// Three-way comparison.
  constexpr auto operator<=>(const ShapeId&) const = default;
  /// Equality comparison.
  constexpr bool operator==(const ShapeId&) const = default;

  /// Ostream output operator.
  friend std::ostream& operator<<(std::ostream& os, ShapeId id) {
    return os << "ShapeId(" << id.value << ")";
  }
};

/// Opaque, deterministic handle to a chain shape in \ref PhysicsWorld2D.
struct ChainId {
  uint32_t value = 0;  ///< Monotonic handle value; zero denotes an invalid handle.

  /// Returns an invalid chain handle.
  static constexpr ChainId Invalid() { return ChainId{0}; }

  /// Returns true if this handle refers to a non-zero chain identifier.
  [[nodiscard]] constexpr bool isValid() const { return value != 0; }

  /// Three-way comparison.
  constexpr auto operator<=>(const ChainId&) const = default;
  /// Equality comparison.
  constexpr bool operator==(const ChainId&) const = default;

  /// Ostream output operator.
  friend std::ostream& operator<<(std::ostream& os, ChainId id) {
    return os << "ChainId(" << id.value << ")";
  }
};

/// Rigid body motion classification.
enum class BodyType : uint8_t {
  Static = 0,     ///< Zero mass, zero velocity; moved only explicitly.
  Kinematic = 1,  ///< Zero mass, velocity driven by caller, moved by solver.
  Dynamic = 2,    ///< Positive mass, simulated under gravity, forces, and collisions.
};

/// Ostream output operator for \ref BodyType.
inline std::ostream& operator<<(std::ostream& os, BodyType type) {
  switch (type) {
    case BodyType::Static: return os << "Static";
    case BodyType::Kinematic: return os << "Kinematic";
    case BodyType::Dynamic: return os << "Dynamic";
  }
  return os << "Unknown";
}

/// Bitmask and group collision filter for shapes.
struct CollisionFilter {
  uint64_t categoryBits = 1;  ///< Categories this shape belongs to.
  uint64_t maskBits =
      std::numeric_limits<uint64_t>::max();  ///< Categories this shape collides with.
  int32_t groupIndex =
      0;  ///< Non-zero group overrides mask: positive always collides, negative never.

  /// Equality comparison.
  bool operator==(const CollisionFilter&) const = default;
};

/// Bitmask and body exclusion filter for ray casts, shape casts, and overlap queries.
struct QueryFilter {
  uint64_t categoryBits = std::numeric_limits<uint64_t>::max();  ///< Query category bits.
  uint64_t maskBits = std::numeric_limits<uint64_t>::max();      ///< Accepted shape category bits.
  bool includeSensors = false;            ///< Whether sensor shapes participate in the query.
  BodyId ignoreBody = BodyId::Invalid();  ///< Optional body excluded from query hits.

  /// Equality comparison.
  bool operator==(const QueryFilter&) const = default;
};

/// Physical surface material for a shape or chain.
struct ShapeMaterial {
  double density = 1.0;            ///< Mass density in kg/m^2.
  double friction = 0.6;           ///< Coulomb friction coefficient (>= 0).
  double restitution = 0.0;        ///< Coefficient of restitution / bounce (>= 0).
  double rollingResistance = 0.0;  ///< Rolling resistance (>= 0).
  double tangentSpeed = 0.0;       ///< Conveyor surface tangent speed in m/s.
  int32_t userMaterialId = 0;      ///< Application material identifier.

  /// Equality comparison.
  bool operator==(const ShapeMaterial&) const = default;
};

/// Common properties applied when attaching a shape to a body.
struct ShapeDesc {
  ShapeMaterial material;           ///< Density, friction, restitution, and surface properties.
  CollisionFilter filter;           ///< Collision categories, mask, and group.
  bool isSensor = false;            ///< Sensors emit overlap events without collision response.
  bool enableContactEvents = true;  ///< Emit contact begin/end events for solid contacts.
  bool enableHitEvents = true;      ///< Emit high-speed contact hit events.
  bool enableSensorEvents = true;   ///< Emit sensor begin/end overlap events.
  uint64_t userTag = 0;             ///< Deterministic application tag associated with the shape.

  /// Equality comparison.
  bool operator==(const ShapeDesc&) const = default;
};

/// Circle geometry in body-local coordinates.
struct CircleShape {
  Vector2d center = Vector2d::Zero();  ///< Circle center in body-local space.
  double radius = 0.5;                 ///< Positive radius in meters.

  /// Equality comparison.
  bool operator==(const CircleShape&) const = default;
};

/// Oriented box geometry in body-local coordinates.
struct BoxShape {
  double halfWidth = 0.5;              ///< Positive half-width along local X in meters.
  double halfHeight = 0.5;             ///< Positive half-height along local Y in meters.
  Vector2d center = Vector2d::Zero();  ///< Local center offset.
  double angle = 0.0;                  ///< Local rotation angle in radians.
  double radius = 0.0;                 ///< Optional corner rounding radius (>= 0).

  /// Equality comparison.
  bool operator==(const BoxShape&) const = default;
};

/// Capsule geometry defined by two semicircle centers and a radius in body-local coordinates.
struct CapsuleShape {
  Vector2d center1 = {0.0, -0.5};  ///< First semicircle center.
  Vector2d center2 = {0.0, 0.5};   ///< Second semicircle center.
  double radius = 0.25;            ///< Positive capsule radius in meters.

  /// Equality comparison.
  bool operator==(const CapsuleShape&) const = default;
};

/// Convex polygon geometry in body-local coordinates (3 to 8 vertices).
struct PolygonShape {
  std::vector<Vector2d> vertices;  ///< Local vertices; hull is computed and validated.
  double radius = 0.0;             ///< Optional skin/corner rounding radius (>= 0).

  /// Equality comparison.
  bool operator==(const PolygonShape&) const = default;
};

/// Polygonal chain geometry attached to a body (typically static terrain).
///
/// One-sided chains collide on the right-hand side of each directed segment `points[i] ->
/// points[i + 1]` (outward for a counter-clockwise loop in Y-up coordinates). Set \ref twoSided
/// to true to generate collision from both sides of the polyline.
struct ChainDesc {
  std::vector<Vector2d> points;  ///< Ordered polyline points in body-local space.
  bool isLoop = false;           ///< True to connect the last point back to the first.
  bool twoSided = false;         ///< True to emit both winding directions for two-sided collision.
  ShapeMaterial material;        ///< Friction, restitution, and surface properties.
  CollisionFilter filter;        ///< Collision filter applied to every chain segment.
  bool enableSensorEvents = true;  ///< Allow sensor shapes to detect this chain.
  uint64_t userTag = 0;            ///< Deterministic application tag.

  /// Equality comparison.
  bool operator==(const ChainDesc&) const = default;
};

/// Options controlling conversion of a \ref donner::Path into one or more collision chains.
struct ChainFromPathOptions {
  bool twoSided = false;           ///< True to generate two-sided collision chains.
  bool forceLoop = false;          ///< True to close open subpaths into loops.
  ShapeMaterial material;          ///< Surface material for generated chains.
  CollisionFilter filter;          ///< Collision filter for generated chains.
  bool enableSensorEvents = true;  ///< Allow sensors to detect generated chains.
  uint64_t userTag = 0;            ///< Deterministic application tag.

  /// Equality comparison.
  bool operator==(const ChainFromPathOptions&) const = default;
};

/// Creation parameters for a rigid body.
struct BodyDesc {
  BodyType type = BodyType::Dynamic;           ///< Static, kinematic, or dynamic.
  Vector2d position = Vector2d::Zero();        ///< Initial world position in meters.
  double angle = 0.0;                          ///< Initial world rotation in radians.
  Vector2d linearVelocity = Vector2d::Zero();  ///< Initial linear velocity in m/s.
  double angularVelocity = 0.0;                ///< Initial angular velocity in rad/s.
  double linearDamping = 0.0;                  ///< Linear velocity damping (>= 0).
  double angularDamping = 0.0;                 ///< Angular velocity damping (>= 0).
  double gravityScale = 1.0;                   ///< Multiplier on world gravity.
  bool fixedRotation = false;                  ///< Prevent rotation when true.
  bool isBullet = false;                       ///< Enable dynamic-vs-dynamic CCD.
  bool allowSleep = true;                      ///< Allow body to sleep when at rest.
  bool enabled = true;                         ///< Whether body participates in simulation.
  std::optional<double> massOverride;          ///< Optional explicit mass (weight) in kg (> 0).
  std::optional<double> inertiaOverride;       ///< Optional explicit rotational inertia in kg*m^2.
  uint64_t userTag = 0;                        ///< Deterministic application tag.

  /// Equality comparison.
  bool operator==(const BodyDesc&) const = default;
};

/// Snapshot of a rigid body's current runtime state.
struct BodyState {
  BodyId id = BodyId::Invalid();               ///< Body identifier.
  BodyType type = BodyType::Static;            ///< Motion type.
  Vector2d position = Vector2d::Zero();        ///< World position in meters.
  double angle = 0.0;                          ///< World rotation in radians.
  Vector2d linearVelocity = Vector2d::Zero();  ///< Linear velocity in m/s.
  double angularVelocity = 0.0;                ///< Angular velocity in rad/s.
  double mass = 0.0;                           ///< Body mass in kg (0 for static/kinematic).
  double inertia = 0.0;                        ///< Rotational inertia in kg*m^2.
  bool fixedRotation = false;                  ///< Whether rotation is locked.
  bool isBullet = false;                       ///< Whether bullet CCD is enabled.
  bool awake = false;                          ///< Whether body is currently awake.
  bool enabled = true;                         ///< Whether body is enabled.
  uint64_t userTag = 0;                        ///< Application tag.

  /// Equality comparison.
  bool operator==(const BodyState&) const = default;
};

/// Event emitted when two solid shapes begin touching during a step.
struct ContactBeginEvent {
  BodyId bodyA = BodyId::Invalid();     ///< First body (canonical order: shapeA <= shapeB).
  BodyId bodyB = BodyId::Invalid();     ///< Second body.
  ShapeId shapeA = ShapeId::Invalid();  ///< First shape (0 if a chain segment without shape id).
  ShapeId shapeB = ShapeId::Invalid();  ///< Second shape.
  Vector2d point = Vector2d::Zero();    ///< World-space contact point.
  Vector2d normal = Vector2d::Zero();   ///< Unit normal pointing from shapeA to shapeB.
  double normalImpulse = 0.0;           ///< Total normal solver impulse in N*s.
  double tangentImpulse = 0.0;          ///< Total tangential friction impulse in N*s.

  /// Equality comparison.
  bool operator==(const ContactBeginEvent&) const = default;
};

/// Event emitted when two solid shapes stop touching during a step.
struct ContactEndEvent {
  BodyId bodyA = BodyId::Invalid();     ///< First body.
  BodyId bodyB = BodyId::Invalid();     ///< Second body.
  ShapeId shapeA = ShapeId::Invalid();  ///< First shape.
  ShapeId shapeB = ShapeId::Invalid();  ///< Second shape.

  /// Equality comparison.
  bool operator==(const ContactEndEvent&) const = default;
};

/// Event emitted when two solid shapes collide faster than the world hit threshold.
struct ContactHitEvent {
  BodyId bodyA = BodyId::Invalid();     ///< First body (canonical order).
  BodyId bodyB = BodyId::Invalid();     ///< Second body.
  ShapeId shapeA = ShapeId::Invalid();  ///< First shape.
  ShapeId shapeB = ShapeId::Invalid();  ///< Second shape.
  Vector2d point = Vector2d::Zero();    ///< World-space impact point.
  Vector2d normal = Vector2d::Zero();   ///< Unit normal pointing from shapeA to shapeB.
  double approachSpeed = 0.0;           ///< Relative approach speed in m/s (> 0).
  double normalImpulse = 0.0;           ///< Normal impulse applied during the step in N*s.
  double tangentImpulse = 0.0;          ///< Tangential friction impulse in N*s.

  /// Equality comparison.
  bool operator==(const ContactHitEvent&) const = default;
};

/// Event emitted when a shape begins overlapping a sensor shape.
struct SensorBeginEvent {
  BodyId sensorBody = BodyId::Invalid();      ///< Body owning the sensor shape.
  ShapeId sensorShape = ShapeId::Invalid();   ///< Sensor shape identifier.
  BodyId visitorBody = BodyId::Invalid();     ///< Body owning the visiting shape.
  ShapeId visitorShape = ShapeId::Invalid();  ///< Visiting shape identifier.

  /// Equality comparison.
  bool operator==(const SensorBeginEvent&) const = default;
};

/// Event emitted when a shape stops overlapping a sensor shape.
struct SensorEndEvent {
  BodyId sensorBody = BodyId::Invalid();      ///< Body owning the sensor shape.
  ShapeId sensorShape = ShapeId::Invalid();   ///< Sensor shape identifier.
  BodyId visitorBody = BodyId::Invalid();     ///< Body owning the visiting shape.
  ShapeId visitorShape = ShapeId::Invalid();  ///< Visiting shape identifier.

  /// Equality comparison.
  bool operator==(const SensorEndEvent&) const = default;
};

/// Result of a ray cast query.
struct RayCastHit {
  BodyId body = BodyId::Invalid();     ///< Hit body identifier.
  ShapeId shape = ShapeId::Invalid();  ///< Hit shape identifier (invalid if chain segment).
  ChainId chain = ChainId::Invalid();  ///< Hit chain identifier (if a chain segment was hit).
  Vector2d point = Vector2d::Zero();   ///< World-space intersection point.
  Vector2d normal = Vector2d::Zero();  ///< World-space outward surface normal.
  double fraction = 0.0;               ///< Fraction along ray translation in [0, 1].

  /// Equality comparison.
  bool operator==(const RayCastHit&) const = default;
};

/// Result of a linear shape cast query.
struct ShapeCastHit {
  BodyId body = BodyId::Invalid();     ///< Hit body identifier.
  ShapeId shape = ShapeId::Invalid();  ///< Hit shape identifier (invalid if chain segment).
  ChainId chain = ChainId::Invalid();  ///< Hit chain identifier (if a chain segment was hit).
  Vector2d point = Vector2d::Zero();   ///< World-space contact point.
  Vector2d normal = Vector2d::Zero();  ///< World-space surface normal pushing the cast shape out.
  double fraction = 0.0;               ///< Fraction along cast translation in [0, 1].
  bool initialOverlap = false;         ///< True if the cast shape overlapped at fraction 0.

  /// Equality comparison.
  bool operator==(const ShapeCastHit&) const = default;
};

/// Configuration for constructing a \ref PhysicsWorld2D.
struct PhysicsWorldConfig {
  Vector2d gravity = {0.0, -9.81};    ///< World gravity acceleration in m/s^2.
  double fixedTimeStep = 1.0 / 60.0;  ///< Fixed simulation step duration in seconds.
  int32_t subStepCount = 4;           ///< Constraint solver sub-steps per fixed step.
  double hitEventThreshold = 0.5;     ///< Minimum approach speed (m/s) to emit hit events.
  double restitutionThreshold = 0.5;  ///< Minimum impact speed (m/s) for bounce restitution.
  bool enableSleep = true;            ///< Allow resting bodies to sleep.
  bool enableContinuous = true;       ///< Enable continuous collision detection.

  /// Equality comparison.
  bool operator==(const PhysicsWorldConfig&) const = default;
};

/// Geometry kind for debug visualization and snapshotting.
enum class ShapeKind : uint8_t {
  Circle = 0,   ///< Circle shape.
  Box = 1,      ///< Oriented box shape.
  Capsule = 2,  ///< Capsule shape.
  Polygon = 3,  ///< Convex polygon shape.
  Chain = 4,    ///< Open or closed chain polyline.
};

/// Ostream output operator for \ref ShapeKind.
inline std::ostream& operator<<(std::ostream& os, ShapeKind kind) {
  switch (kind) {
    case ShapeKind::Circle: return os << "Circle";
    case ShapeKind::Box: return os << "Box";
    case ShapeKind::Capsule: return os << "Capsule";
    case ShapeKind::Polygon: return os << "Polygon";
    case ShapeKind::Chain: return os << "Chain";
  }
  return os << "Unknown";
}

/// World-space geometry record emitted for debug rendering.
struct DebugShapeRecord {
  BodyId body = BodyId::Invalid();             ///< Owning body identifier.
  BodyType bodyType = BodyType::Static;        ///< Owning body motion type.
  ShapeKind kind = ShapeKind::Circle;          ///< Geometry variant.
  bool isSensor = false;                       ///< Whether this shape is a sensor.
  bool awake = false;                          ///< Whether owning body is awake.
  bool enabled = true;                         ///< Whether owning body is enabled.
  bool isLoop = false;                         ///< For chains: true if closed loop.
  Vector2d bodyPosition = Vector2d::Zero();    ///< Owning body world position.
  Vector2d linearVelocity = Vector2d::Zero();  ///< Owning body linear velocity.
  double bodyAngle = 0.0;                      ///< Owning body world angle in radians.
  Vector2d center1 = Vector2d::Zero();         ///< World-space circle center or capsule center1.
  Vector2d center2 = Vector2d::Zero();         ///< World-space capsule center2.
  double radius = 0.0;           ///< Radius for circle, capsule, or rounded box/polygon.
  std::vector<Vector2d> points;  ///< World-space vertices for box, polygon, or chain.

  /// Equality comparison.
  bool operator==(const DebugShapeRecord&) const = default;
};

/// Complete, serializable snapshot of a \ref PhysicsWorld2D for deterministic save/restore.
struct PhysicsSnapshot {
  /// Serialized state of a single body.
  struct BodyRecord {
    BodyId id;
    BodyDesc desc;
    bool awake = true;
    double rotCos = 1.0;
    double rotSin = 0.0;
    bool hasExactRotation = false;
    bool operator==(const BodyRecord&) const = default;
  };

  /// Serialized state of a single primitive shape.
  struct ShapeRecord {
    ShapeId id;
    BodyId body;
    ShapeKind kind = ShapeKind::Circle;
    ShapeDesc desc;
    CircleShape circle;
    BoxShape box;
    CapsuleShape capsule;
    PolygonShape polygon;
    bool operator==(const ShapeRecord&) const = default;
  };

  /// Serialized state of a single chain.
  struct ChainRecord {
    ChainId id;
    BodyId body;
    ChainDesc desc;
    bool operator==(const ChainRecord&) const = default;
  };

  PhysicsWorldConfig config;        ///< World configuration.
  uint64_t stepCount = 0;           ///< Number of fixed steps completed.
  double accumulator = 0.0;         ///< Unconsumed time accumulator in seconds.
  uint32_t nextBodyId = 1;          ///< Next monotonic body handle value.
  uint32_t nextShapeId = 1;         ///< Next monotonic shape handle value.
  uint32_t nextChainId = 1;         ///< Next monotonic chain handle value.
  std::vector<BodyRecord> bodies;   ///< Live bodies in ascending ID order.
  std::vector<ShapeRecord> shapes;  ///< Live shapes in ascending ID order.
  std::vector<ChainRecord> chains;  ///< Live chains in ascending ID order.

  /// Equality comparison.
  bool operator==(const PhysicsSnapshot&) const = default;
};

/// Serialize a \ref PhysicsSnapshot into a compact, versioned little-endian binary buffer.
///
/// @param snapshot Snapshot to serialize.
/// @return Binary payload, or \ref PhysicsError::LimitExceeded if the snapshot exceeds limits.
Expected<std::vector<uint8_t>, PhysicsError> SerializeSnapshot(const PhysicsSnapshot& snapshot);

/// Deserialize and validate a binary payload produced by \ref SerializeSnapshot.
///
/// Checks header magic, version, byte sizes, and all element counts before allocating memory.
/// Refuses truncated, trailing-garbage, non-finite, or over-limit payloads without repairing them.
///
/// @param bytes Untrusted input byte span.
/// @return Validated snapshot, or \ref PhysicsError::InvalidSnapshot / \ref
/// PhysicsError::LimitExceeded.
Expected<PhysicsSnapshot, PhysicsError> DeserializeSnapshot(std::span<const uint8_t> bytes);

}  // namespace donner::engine
