#pragma once
/// @file

#include <cstdint>

#include "donner/base/Expected.h"
#include "donner/base/Vector2.h"
#include "donner/engine/physics2d/PhysicsTypes.h"
#include "donner/engine/physics2d/PhysicsWorld2D.h"

namespace donner::engine {

/// Tuning parameters for \ref CharacterController2D.
struct CharacterConfig2D {
  /// Capsule hemisphere radius in meters (> 0).
  double radius = 0.35;
  /// Total capsule height in meters (>= 2 * radius).
  double height = 1.6;
  /// Collision skin margin in meters (> 0).
  double skinWidth = 0.01;

  /// Maximum horizontal running speed in m/s (>= 0).
  double maxRunSpeed = 6.0;
  /// Horizontal ground acceleration in m/s^2 (> 0).
  double groundAcceleration = 50.0;
  /// Horizontal ground deceleration when stopping or reversing in m/s^2 (> 0).
  double groundDeceleration = 60.0;
  /// Horizontal air acceleration in m/s^2 (>= 0).
  double airAcceleration = 30.0;
  /// Horizontal air deceleration when no input is held in m/s^2 (>= 0).
  double airDeceleration = 10.0;

  /// Downward gravity magnitude in m/s^2 (>= 0; applied along -Y).
  double gravity = 25.0;
  /// Maximum downward fall speed in m/s (> 0).
  double maxFallSpeed = 30.0;

  /// Initial upward jump velocity in m/s (> 0).
  double jumpSpeed = 11.0;
  /// Velocity multiplier applied once when jump is released while rising (in (0, 1]).
  double jumpCutMultiplier = 0.5;
  /// Extra gravity multiplier while rising after jump is released (>= 1.0).
  double jumpReleaseGravityMultiplier = 2.0;

  /// Grace period after leaving a ledge where jumping is still permitted (seconds, >= 0).
  double coyoteTimeSeconds = 0.10;
  /// Pre-landing window that queues an early jump press (seconds, >= 0).
  double jumpBufferSeconds = 0.10;

  /// Maximum walkable slope angle in radians (in [0, pi/2)).
  double maxSlopeAngleRadians = 0.7853981633974483;  ///< 45 degrees.
  /// Maximum vertical step riser height climbed automatically while grounded (meters, >= 0).
  double stepHeight = 0.35;
  /// Maximum downward snap distance to remain grounded when walking down slopes (meters, >= 0).
  double slopeSnapDistance = 0.25;

  /// Collision category bit assigned to an attached kinematic body.
  uint64_t characterCategoryBits = 1ULL << 2;
  /// Category mask for solid world geometry.
  uint64_t solidMask = 1ULL << 0;
  /// Category mask for one-way platforms (solid only from above).
  uint64_t oneWayMask = 1ULL << 1;
  /// Tolerance below the capsule feet when checking whether the character started above a one-way
  /// platform (meters, >= 0).
  double oneWayTolerance = 0.05;
  /// Duration for which one-way platforms are ignored after requesting drop-through (seconds).
  double dropThroughDuration = 0.20;

  /// Linear horizontal drag coefficient applied during knockback (1/s, >= 0).
  double knockbackDrag = 0.0;

  /// Equality comparison.
  bool operator==(const CharacterConfig2D&) const = default;
};

/// Per-step player input for \ref CharacterController2D.
struct CharacterInput2D {
  double moveX = 0.0;        ///< Desired horizontal movement direction in [-1, 1].
  bool jumpPressed = false;  ///< True on the step jump is newly pressed.
  bool jumpHeld = false;     ///< True while jump button remains held.
  bool dropThrough = false;  ///< True to drop through a one-way platform.

  /// Equality comparison.
  bool operator==(const CharacterInput2D&) const = default;
};

/// Snapshot of \ref CharacterController2D runtime state.
struct CharacterState2D {
  Vector2d position = Vector2d::Zero();     ///< Capsule center in world space.
  Vector2d velocity = Vector2d::Zero();     ///< Current character velocity in m/s.
  Vector2d groundNormal = {0.0, 1.0};       ///< Normal of the current ground surface.
  BodyId groundBody = BodyId::Invalid();    ///< Body the character is currently standing on.
  BodyId attachedBody = BodyId::Invalid();  ///< Optional synced kinematic body in the world.
  bool grounded = false;                    ///< True if standing on walkable ground.
  bool onSlope = false;                     ///< True if grounded on a non-flat walkable slope.
  bool hitCeiling = false;                  ///< True if the last step contacted a ceiling.
  bool hitWall = false;                     ///< True if the last step contacted a steep wall.
  bool jumpedThisStep = false;              ///< True if a jump triggered during the last step.
  bool steppedUpThisStep = false;           ///< True if a step climb occurred in the last step.
  double coyoteTimer = 0.0;                 ///< Remaining coyote time in seconds.
  double jumpBufferTimer = 0.0;             ///< Remaining jump buffer time in seconds.
  double knockbackTimer = 0.0;              ///< Remaining knockback control-override time.
  double dropThroughTimer = 0.0;            ///< Remaining one-way drop-through window.
  bool jumpActive = false;                  ///< True while ascending from a player jump.
  bool jumpCutApplied = false;              ///< True once variable-jump release cut ran.
  Vector2d lastGroundBodyPosition =
      Vector2d::Zero();                    ///< Last observed position of \ref groundBody.
  bool hasLastGroundBodyPosition = false;  ///< True if \ref lastGroundBodyPosition is set.

  /// Equality comparison.
  bool operator==(const CharacterState2D&) const = default;
};

/**
 * Kinematic capsule character controller for 2D platformers operating over \ref PhysicsWorld2D.
 *
 * Uses Y-up world coordinates (`+Y` up, gravity along `-Y`). Supports walkable slopes, automatic
 * step climbing, coyote time, jump buffering, variable jump height, one-way platforms, moving
 * platforms, and timed knockback that overrides player control.
 */
class CharacterController2D {
public:
  /**
   * Construct a controller with validated configuration and starting capsule center position.
   *
   * @param config Character movement and collision settings.
   * @param initialPosition Initial world-space center of the character capsule.
   */
  explicit CharacterController2D(const CharacterConfig2D& config = {},
                                 Vector2d initialPosition = Vector2d::Zero());

  /**
   * Strictly validate \p config and construct a controller.
   *
   * @param config Character movement and collision settings.
   * @param initialPosition Initial world-space center of the character capsule.
   * @return Constructed controller, or \ref PhysicsError::InvalidArgument on invalid parameters.
   */
  static Expected<CharacterController2D, PhysicsError> Create(
      const CharacterConfig2D& config, Vector2d initialPosition = Vector2d::Zero());

  /**
   * Create and attach a kinematic capsule body in \p world synchronized with this controller.
   *
   * Internal sweep queries automatically ignore this attached body so the character never collides
   * with itself while sensors, projectiles, and debug rendering still observe the capsule.
   *
   * @param world Physics world that will own the kinematic body.
   * @return Created body identifier, or an error if body/shape creation fails.
   */
  Expected<BodyId, PhysicsError> attachKinematicBody(PhysicsWorld2D& world);

  /// Associate an existing body identifier to be ignored by queries and synced on update.
  void setAttachedBody(BodyId bodyId);

  /// Advance the character controller by \p dt seconds against \p world using \p input.
  void update(PhysicsWorld2D& world, double dt, const CharacterInput2D& input);

  /**
   * Apply a knockback velocity that overrides player horizontal and jump controls for
   * \p durationSeconds.
   *
   * @param velocity Knockback velocity in m/s.
   * @param durationSeconds Override duration in seconds (>= 0).
   */
  Expected<void, PhysicsError> applyKnockback(Vector2d velocity, double durationSeconds);

  /// Teleport the character capsule center to \p position (optionally syncing an attached body).
  Expected<void, PhysicsError> setPosition(Vector2d position, PhysicsWorld2D* world = nullptr);

  /// Directly override character velocity in m/s.
  Expected<void, PhysicsError> setVelocity(Vector2d velocity);

  /// Returns the current world-space capsule geometry.
  [[nodiscard]] CapsuleShape worldCapsule() const;

  /// Returns the current controller configuration.
  [[nodiscard]] const CharacterConfig2D& config() const UTILS_LIFETIME_BOUND { return config_; }

  /// Returns the complete runtime state of the controller.
  [[nodiscard]] const CharacterState2D& state() const UTILS_LIFETIME_BOUND { return state_; }

  /// Restore controller runtime state from a previously captured \ref CharacterState2D.
  Expected<void, PhysicsError> restoreState(const CharacterState2D& state,
                                            PhysicsWorld2D* world = nullptr);

  /// Returns true while knockback control override is active.
  [[nodiscard]] bool isKnockedBack() const { return state_.knockbackTimer > 0.0; }

  /// Compute a deterministic 64-bit FNV-1a hash of the controller state.
  [[nodiscard]] uint64_t stateHash() const;

private:
  CharacterConfig2D config_;
  CharacterState2D state_;
};

}  // namespace donner::engine
