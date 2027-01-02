#include "donner/engine/physics2d/CharacterController2D.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

namespace donner::engine {

namespace {

constexpr double kEpsilon = 1e-6;
constexpr double kBox2dLinearSlop = 0.005;
constexpr int kMaxSlideIterations = 4;
constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

bool IsFinite(double v) {
  return std::isfinite(v);
}

bool IsFinite(Vector2d v) {
  return std::isfinite(v.x) && std::isfinite(v.y);
}

Expected<void, PhysicsError> ValidateConfig(const CharacterConfig2D& cfg) {
  if (!IsFinite(cfg.radius) || cfg.radius <= 0.0 || !IsFinite(cfg.height) ||
      cfg.height < 2.0 * cfg.radius || !IsFinite(cfg.skinWidth) || cfg.skinWidth <= 0.0 ||
      cfg.skinWidth >= cfg.radius * 0.5 || !IsFinite(cfg.maxRunSpeed) || cfg.maxRunSpeed < 0.0 ||
      !IsFinite(cfg.groundAcceleration) || cfg.groundAcceleration <= 0.0 ||
      !IsFinite(cfg.groundDeceleration) || cfg.groundDeceleration <= 0.0 ||
      !IsFinite(cfg.airAcceleration) || cfg.airAcceleration < 0.0 ||
      !IsFinite(cfg.airDeceleration) || cfg.airDeceleration < 0.0 || !IsFinite(cfg.gravity) ||
      cfg.gravity < 0.0 || !IsFinite(cfg.maxFallSpeed) || cfg.maxFallSpeed <= 0.0 ||
      !IsFinite(cfg.jumpSpeed) || cfg.jumpSpeed <= 0.0 || !IsFinite(cfg.jumpCutMultiplier) ||
      cfg.jumpCutMultiplier <= 0.0 || cfg.jumpCutMultiplier > 1.0 ||
      !IsFinite(cfg.jumpReleaseGravityMultiplier) || cfg.jumpReleaseGravityMultiplier < 1.0 ||
      !IsFinite(cfg.coyoteTimeSeconds) || cfg.coyoteTimeSeconds < 0.0 ||
      !IsFinite(cfg.jumpBufferSeconds) || cfg.jumpBufferSeconds < 0.0 ||
      !IsFinite(cfg.maxSlopeAngleRadians) || cfg.maxSlopeAngleRadians < 0.0 ||
      cfg.maxSlopeAngleRadians >= 1.56 || !IsFinite(cfg.stepHeight) || cfg.stepHeight < 0.0 ||
      !IsFinite(cfg.slopeSnapDistance) || cfg.slopeSnapDistance < 0.0 ||
      !IsFinite(cfg.oneWayTolerance) || cfg.oneWayTolerance < 0.0 ||
      !IsFinite(cfg.dropThroughDuration) || cfg.dropThroughDuration < 0.0 ||
      !IsFinite(cfg.knockbackDrag) || cfg.knockbackDrag < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  return {};
}

CapsuleShape MakeCapsuleAt(const CharacterConfig2D& cfg, Vector2d center,
                           double radiusOffset = 0.0) {
  const double halfSegment = std::max(0.0, 0.5 * cfg.height - cfg.radius);
  return CapsuleShape{
      Vector2d(center.x, center.y - halfSegment),
      Vector2d(center.x, center.y + halfSegment),
      std::max(1e-4, cfg.radius + radiusOffset),
  };
}

double MoveTowards(double current, double target, double maxDelta) {
  if (std::abs(target - current) <= maxDelta) {
    return target;
  }
  return current + (target > current ? maxDelta : -maxDelta);
}

struct SweepResult {
  bool hit = false;
  ShapeCastHit castHit;
  bool isOneWay = false;
};

SweepResult SweepCapsule(const PhysicsWorld2D& world, const CharacterConfig2D& cfg,
                         Vector2d startPos, Vector2d delta, bool allowOneWay, BodyId ignoreBody,
                         BodyId extraIgnoreBody = BodyId::Invalid()) {
  SweepResult best;
  if (delta.lengthSquared() <= 1e-16) {
    return best;
  }

  const double minGroundNormalY = std::cos(cfg.maxSlopeAngleRadians);
  // INVARIANT: Box2D b2ShapeCast subtracts B2_LINEAR_SLOP (0.005 m) from the total proxy radius,
  // so pad the sweep proxy by kBox2dLinearSlop to detect hits at the true capsule surface.
  const CapsuleShape cap = MakeCapsuleAt(cfg, startPos, kBox2dLinearSlop);

  if (cfg.solidMask != 0) {
    QueryFilter filter;
    filter.categoryBits = cfg.characterCategoryBits;
    filter.maskBits = cfg.solidMask;
    filter.includeSensors = false;
    filter.ignoreBody = ignoreBody;

    bool sawInitialOverlap = false;
    const std::vector<ShapeCastHit> hits = world.castCapsuleAll(cap, delta, filter);
    for (const ShapeCastHit& h : hits) {
      if (h.body == extraIgnoreBody) {
        continue;
      }
      if (h.initialOverlap) {
        sawInitialOverlap = true;
        continue;
      }
      best.hit = true;
      best.castHit = h;
      best.isOneWay = false;
      break;
    }

    if (!best.hit && sawInitialOverlap) {
      // INVARIANT: Fall back to a slightly shrunk capsule sweep when starting within skin slop so
      // a minor numerical contact never lets the character tunnel through solid geometry.
      const CapsuleShape shrunkCap = MakeCapsuleAt(cfg, startPos, -cfg.skinWidth * 0.5);
      const std::vector<ShapeCastHit> fallbackHits = world.castCapsuleAll(shrunkCap, delta, filter);
      for (const ShapeCastHit& h : fallbackHits) {
        if (h.body == extraIgnoreBody || h.initialOverlap) {
          continue;
        }
        best.hit = true;
        best.castHit = h;
        best.isOneWay = false;
        break;
      }
    }
  }

  if (allowOneWay && cfg.oneWayMask != 0 && delta.y <= 0.0) {
    QueryFilter filter;
    filter.categoryBits = cfg.characterCategoryBits;
    filter.maskBits = cfg.oneWayMask;
    filter.includeSensors = false;
    filter.ignoreBody = ignoreBody;

    const double feetY = startPos.y - 0.5 * cfg.height;
    const std::vector<ShapeCastHit> hits = world.castCapsuleAll(cap, delta, filter);
    for (const ShapeCastHit& h : hits) {
      if (h.body == extraIgnoreBody || h.initialOverlap) {
        continue;
      }
      if (h.normal.y < minGroundNormalY) {
        continue;
      }
      if (feetY < h.point.y - cfg.oneWayTolerance) {
        continue;
      }
      if (!best.hit || h.fraction < best.castHit.fraction) {
        best.hit = true;
        best.castHit = h;
        best.isOneWay = true;
      }
      break;
    }
  }

  return best;
}

void HashBytes(uint64_t& hash, const void* data, std::size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= static_cast<uint64_t>(bytes[i]);
    hash *= kFnvPrime;
  }
}

void HashFloat(uint64_t& hash, double value) {
  const float f = static_cast<float>(value);
  uint32_t bits = 0;
  if (std::isnan(f)) {
    bits = 0x7FC00000U;
  } else if (f == 0.0f) {
    bits = 0U;
  } else {
    bits = std::bit_cast<uint32_t>(f);
  }
  HashBytes(hash, &bits, sizeof(bits));
}

}  // namespace

CharacterController2D::CharacterController2D(const CharacterConfig2D& config,
                                             Vector2d initialPosition)
    : config_(config) {
  if (!ValidateConfig(config_).has_value()) {
    config_ = CharacterConfig2D{};
  }
  state_.position = IsFinite(initialPosition) ? initialPosition : Vector2d::Zero();
}

Expected<CharacterController2D, PhysicsError> CharacterController2D::Create(
    const CharacterConfig2D& config, Vector2d initialPosition) {
  if (auto valid = ValidateConfig(config); !valid.has_value()) {
    return Unexpected(valid.error());
  }
  if (!IsFinite(initialPosition)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  return CharacterController2D(config, initialPosition);
}

Expected<BodyId, PhysicsError> CharacterController2D::attachKinematicBody(PhysicsWorld2D& world) {
  BodyDesc bodyDesc;
  bodyDesc.type = BodyType::Kinematic;
  bodyDesc.position = state_.position;
  bodyDesc.fixedRotation = true;
  Expected<BodyId, PhysicsError> bodyId = world.createBody(bodyDesc);
  if (!bodyId.has_value()) {
    return Unexpected(bodyId.error());
  }

  ShapeDesc shapeDesc;
  shapeDesc.filter.categoryBits = config_.characterCategoryBits;
  shapeDesc.filter.maskBits = config_.solidMask | config_.oneWayMask;
  shapeDesc.material.density = 0.0;
  shapeDesc.material.friction = 0.0;
  shapeDesc.enableContactEvents = true;
  shapeDesc.enableSensorEvents = true;

  const CapsuleShape localCapsule = MakeCapsuleAt(config_, Vector2d::Zero());
  Expected<ShapeId, PhysicsError> shapeId =
      world.addCapsule(bodyId.value(), localCapsule, shapeDesc);
  if (!shapeId.has_value()) {
    world.destroyBody(bodyId.value());
    return Unexpected(shapeId.error());
  }

  state_.attachedBody = bodyId.value();
  return bodyId.value();
}

void CharacterController2D::setAttachedBody(BodyId bodyId) {
  state_.attachedBody = bodyId;
}

Expected<void, PhysicsError> CharacterController2D::applyKnockback(Vector2d velocity,
                                                                   double durationSeconds) {
  if (!IsFinite(velocity) || !IsFinite(durationSeconds) || durationSeconds < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  state_.velocity = velocity;
  state_.knockbackTimer = durationSeconds;
  state_.coyoteTimer = 0.0;
  state_.jumpBufferTimer = 0.0;
  state_.jumpActive = false;
  state_.jumpCutApplied = false;
  if (velocity.y > 0.0) {
    state_.grounded = false;
    state_.onSlope = false;
    state_.groundBody = BodyId::Invalid();
    state_.hasLastGroundBodyPosition = false;
  }
  return {};
}

Expected<void, PhysicsError> CharacterController2D::setPosition(Vector2d position,
                                                                PhysicsWorld2D* world) {
  if (!IsFinite(position)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  state_.position = position;
  if (world != nullptr && state_.attachedBody.isValid() &&
      world->isBodyValid(state_.attachedBody)) {
    return world->setBodyTransform(state_.attachedBody, state_.position, 0.0);
  }
  return {};
}

Expected<void, PhysicsError> CharacterController2D::setVelocity(Vector2d velocity) {
  if (!IsFinite(velocity)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  state_.velocity = velocity;
  return {};
}

CapsuleShape CharacterController2D::worldCapsule() const {
  return MakeCapsuleAt(config_, state_.position);
}

Expected<void, PhysicsError> CharacterController2D::restoreState(const CharacterState2D& state,
                                                                 PhysicsWorld2D* world) {
  if (!IsFinite(state.position) || !IsFinite(state.velocity) || !IsFinite(state.groundNormal) ||
      !IsFinite(state.coyoteTimer) || state.coyoteTimer < 0.0 || !IsFinite(state.jumpBufferTimer) ||
      state.jumpBufferTimer < 0.0 || !IsFinite(state.knockbackTimer) ||
      state.knockbackTimer < 0.0 || !IsFinite(state.dropThroughTimer) ||
      state.dropThroughTimer < 0.0 || !IsFinite(state.lastGroundBodyPosition)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  state_ = state;
  if (world != nullptr && state_.attachedBody.isValid() &&
      world->isBodyValid(state_.attachedBody)) {
    return world->setBodyTransform(state_.attachedBody, state_.position, 0.0);
  }
  return {};
}

void CharacterController2D::update(PhysicsWorld2D& world, double dt,
                                   const CharacterInput2D& input) {
  if (!IsFinite(dt) || dt <= 0.0) {
    return;
  }

  const double minGroundNormalY = std::cos(config_.maxSlopeAngleRadians);
  const bool wasGrounded = state_.grounded;
  state_.jumpedThisStep = false;
  state_.steppedUpThisStep = false;
  state_.hitCeiling = false;
  state_.hitWall = false;

  if (state_.dropThroughTimer > 0.0) {
    state_.dropThroughTimer = std::max(0.0, state_.dropThroughTimer - dt);
  }

  if (state_.grounded && state_.groundBody.isValid()) {
    const std::optional<BodyState> groundState = world.bodyState(state_.groundBody);
    if (groundState.has_value() && state_.hasLastGroundBodyPosition) {
      const Vector2d platformDelta = groundState->position - state_.lastGroundBodyPosition;
      if (platformDelta.lengthSquared() > 1e-14) {
        const BodyId ignorePlatform =
            (platformDelta.y > 0.0) ? state_.groundBody : BodyId::Invalid();
        const bool allowOneWayCarry = (state_.dropThroughTimer <= 0.0) && (platformDelta.y <= 0.0);
        const SweepResult carryHit =
            SweepCapsule(world, config_, state_.position, platformDelta, allowOneWayCarry,
                         state_.attachedBody, ignorePlatform);
        if (carryHit.hit) {
          const double dist = platformDelta.length();
          const double safeDist =
              std::max(0.0, carryHit.castHit.fraction * dist - config_.skinWidth);
          state_.position += platformDelta * (safeDist / dist);
        } else {
          state_.position += platformDelta;
        }
      }
      state_.lastGroundBodyPosition = groundState->position;
    } else if (!groundState.has_value()) {
      state_.grounded = false;
      state_.groundBody = BodyId::Invalid();
      state_.hasLastGroundBodyPosition = false;
    }
  }

  const bool knockedBack = state_.knockbackTimer > 0.0;
  if (knockedBack) {
    state_.knockbackTimer = std::max(0.0, state_.knockbackTimer - dt);
    if (config_.knockbackDrag > 0.0) {
      const double factor = std::max(0.0, 1.0 - config_.knockbackDrag * dt);
      state_.velocity.x *= factor;
    }
  } else {
    if (input.dropThrough && state_.grounded) {
      state_.dropThroughTimer = config_.dropThroughDuration;
      state_.grounded = false;
      state_.onSlope = false;
      state_.groundBody = BodyId::Invalid();
      state_.hasLastGroundBodyPosition = false;
    }

    if (state_.grounded) {
      state_.coyoteTimer = config_.coyoteTimeSeconds;
    }

    if (input.jumpPressed) {
      state_.jumpBufferTimer = config_.jumpBufferSeconds;
    }

    const double clampedMoveX = std::clamp(IsFinite(input.moveX) ? input.moveX : 0.0, -1.0, 1.0);
    const double targetVx = clampedMoveX * config_.maxRunSpeed;
    const bool hasInput = std::abs(clampedMoveX) > kEpsilon;
    const bool acceleratingOnGround = hasInput && (state_.velocity.x * clampedMoveX >= 0.0 ||
                                                   std::abs(state_.velocity.x) <= kEpsilon);
    double accel = 0.0;
    if (state_.grounded) {
      accel = acceleratingOnGround ? config_.groundAcceleration : config_.groundDeceleration;
    } else {
      accel = hasInput ? config_.airAcceleration : config_.airDeceleration;
    }
    state_.velocity.x = MoveTowards(state_.velocity.x, targetVx, accel * dt);

    const bool canJump = state_.grounded || state_.coyoteTimer > 0.0;
    const bool wantsJump = input.jumpPressed || state_.jumpBufferTimer > 0.0;
    if (wantsJump && canJump) {
      state_.velocity.y = config_.jumpSpeed;
      state_.grounded = false;
      state_.onSlope = false;
      state_.groundBody = BodyId::Invalid();
      state_.hasLastGroundBodyPosition = false;
      state_.coyoteTimer = 0.0;
      state_.jumpBufferTimer = 0.0;
      state_.jumpedThisStep = true;
      state_.jumpActive = true;
      state_.jumpCutApplied = false;
    } else {
      if (!state_.grounded) {
        state_.coyoteTimer = std::max(0.0, state_.coyoteTimer - dt);
      }
      if (!input.jumpPressed) {
        state_.jumpBufferTimer = std::max(0.0, state_.jumpBufferTimer - dt);
      }
    }

    if (state_.jumpActive && state_.velocity.y > 0.0 && !input.jumpHeld) {
      if (!state_.jumpCutApplied) {
        state_.velocity.y *= config_.jumpCutMultiplier;
        state_.jumpCutApplied = true;
      }
    }
  }

  double effectiveGravity = config_.gravity;
  if (!knockedBack && state_.jumpActive && state_.velocity.y > 0.0 && !input.jumpHeld) {
    effectiveGravity *= config_.jumpReleaseGravityMultiplier;
  }

  if (!state_.grounded || state_.jumpedThisStep) {
    state_.velocity.y = std::max(-config_.maxFallSpeed, state_.velocity.y - effectiveGravity * dt);
  } else {
    state_.velocity.y = 0.0;
  }

  const bool allowOneWay = (state_.dropThroughTimer <= 0.0);

  auto tryStepUp = [&](double remainingDx) -> bool {
    if (config_.stepHeight <= 0.0 || std::abs(remainingDx) <= kEpsilon) {
      return false;
    }
    const Vector2d upDelta(0.0, config_.stepHeight);
    const SweepResult upHit =
        SweepCapsule(world, config_, state_.position, upDelta, false, state_.attachedBody);
    double upDist = config_.stepHeight;
    if (upHit.hit) {
      upDist = std::max(0.0, upHit.castHit.fraction * config_.stepHeight - config_.skinWidth);
    }
    if (upDist <= config_.skinWidth) {
      return false;
    }

    const Vector2d liftedPos = state_.position + Vector2d(0.0, upDist);
    const double dirSign = (remainingDx > 0.0 ? 1.0 : -1.0);
    const double minProbeAdvance =
        std::max(std::abs(remainingDx), std::max(config_.skinWidth * 4.0, 0.04));
    const Vector2d fwdDelta(dirSign * minProbeAdvance, 0.0);
    const SweepResult fwdHit =
        SweepCapsule(world, config_, liftedPos, fwdDelta, false, state_.attachedBody);
    double fwdDist = minProbeAdvance;
    if (fwdHit.hit) {
      fwdDist = std::max(0.0, fwdHit.castHit.fraction * minProbeAdvance - config_.skinWidth);
    }
    if (fwdDist <= config_.skinWidth) {
      return false;
    }

    const double actualDx =
        dirSign * std::min(fwdDist, std::max(std::abs(remainingDx), config_.skinWidth * 3.0));
    const Vector2d steppedTopPos = liftedPos + Vector2d(actualDx, 0.0);
    const double downRange = upDist + config_.skinWidth * 2.0;
    const SweepResult downHit = SweepCapsule(
        world, config_, steppedTopPos, Vector2d(0.0, -downRange), allowOneWay, state_.attachedBody);
    if (!downHit.hit || downHit.castHit.normal.y < minGroundNormalY) {
      return false;
    }

    const double dropDist = std::max(0.0, downHit.castHit.fraction * downRange - config_.skinWidth);
    const Vector2d landedPos = steppedTopPos + Vector2d(0.0, -dropDist);
    if (landedPos.y <= state_.position.y + 1e-4 ||
        landedPos.y - state_.position.y > config_.stepHeight + config_.skinWidth) {
      return false;
    }

    state_.position = landedPos;
    state_.grounded = true;
    state_.groundNormal = downHit.castHit.normal;
    state_.groundBody = downHit.castHit.body;
    state_.onSlope = (state_.groundNormal.y < 0.999);
    state_.steppedUpThisStep = true;
    return true;
  };

  const double rawDx = state_.velocity.x * dt;
  if (std::abs(rawDx) > 1e-9) {
    Vector2d horizRemaining;
    if (state_.grounded && state_.groundNormal.y >= minGroundNormalY) {
      const Vector2d slopeTangent(state_.groundNormal.y, -state_.groundNormal.x);
      horizRemaining = slopeTangent * rawDx;
    } else {
      horizRemaining = Vector2d(rawDx, 0.0);
    }

    for (int iter = 0; iter < kMaxSlideIterations && horizRemaining.lengthSquared() > 1e-12;
         ++iter) {
      const double moveLen = horizRemaining.length();
      const SweepResult hit =
          SweepCapsule(world, config_, state_.position, horizRemaining,
                       allowOneWay && horizRemaining.y <= 0.0, state_.attachedBody);
      if (!hit.hit) {
        state_.position += horizRemaining;
        horizRemaining = Vector2d::Zero();
        break;
      }

      const double safeDist = std::max(0.0, hit.castHit.fraction * moveLen - config_.skinWidth);
      state_.position += horizRemaining * (safeDist / moveLen);
      const double remainingFraction = std::max(0.0, 1.0 - safeDist / moveLen);
      horizRemaining *= remainingFraction;

      const Vector2d n = hit.castHit.normal;
      if (n.y >= minGroundNormalY) {
        state_.grounded = true;
        state_.groundNormal = n;
        state_.groundBody = hit.castHit.body;
        state_.onSlope = (n.y < 0.999);
        const double vn = horizRemaining.dot(n);
        if (vn < 0.0) {
          horizRemaining -= n * vn;
        }
      } else {
        if ((wasGrounded || state_.grounded) && std::abs(n.x) > 0.7 && !knockedBack &&
            tryStepUp(horizRemaining.x)) {
          horizRemaining = Vector2d::Zero();
          break;
        }
        state_.hitWall = true;
        const double vn = horizRemaining.dot(n);
        if (vn < 0.0) {
          horizRemaining -= n * vn;
        }
        const double velN = state_.velocity.dot(n);
        if (velN < 0.0) {
          state_.velocity -= n * velN;
        }
        if (std::abs(n.x) > 0.9) {
          break;
        }
      }
    }
  }

  bool landedThisStep = false;
  Vector2d vertRemaining(0.0, state_.velocity.y * dt);
  if (std::abs(vertRemaining.y) > 1e-9) {
    for (int iter = 0; iter < kMaxSlideIterations && vertRemaining.lengthSquared() > 1e-12;
         ++iter) {
      const double moveLen = vertRemaining.length();
      const SweepResult hit =
          SweepCapsule(world, config_, state_.position, vertRemaining,
                       allowOneWay && vertRemaining.y <= 0.0, state_.attachedBody);
      if (!hit.hit) {
        state_.position += vertRemaining;
        vertRemaining = Vector2d::Zero();
        break;
      }

      const double safeDist = std::max(0.0, hit.castHit.fraction * moveLen - config_.skinWidth);
      state_.position += vertRemaining * (safeDist / moveLen);
      const double remainingFraction = std::max(0.0, 1.0 - safeDist / moveLen);
      vertRemaining *= remainingFraction;

      const Vector2d n = hit.castHit.normal;
      if (n.y >= minGroundNormalY && vertRemaining.y <= 0.0) {
        state_.grounded = true;
        state_.groundNormal = n;
        state_.groundBody = hit.castHit.body;
        state_.onSlope = (n.y < 0.999);
        state_.velocity.y = 0.0;
        landedThisStep = true;
        break;
      }
      if (n.y < -0.5 && state_.velocity.y > 0.0) {
        state_.hitCeiling = true;
        state_.velocity.y = 0.0;
        state_.jumpActive = false;
        break;
      }
      const double vn = vertRemaining.dot(n);
      if (vn < 0.0) {
        vertRemaining -= n * vn;
      }
      const double velN = state_.velocity.dot(n);
      if (velN < 0.0) {
        state_.velocity -= n * velN;
      }
    }
  }

  if (!state_.jumpedThisStep && state_.velocity.y <= 0.0 && !landedThisStep) {
    const double probeDist = wasGrounded
                                 ? std::max(config_.slopeSnapDistance, config_.skinWidth * 3.0)
                                 : (config_.skinWidth * 2.5);
    const SweepResult probe =
        SweepCapsule(world, config_, state_.position, Vector2d(0.0, -probeDist), allowOneWay,
                     state_.attachedBody);
    if (probe.hit && probe.castHit.normal.y >= minGroundNormalY) {
      const double snapDist = std::max(0.0, probe.castHit.fraction * probeDist - config_.skinWidth);
      if (wasGrounded || snapDist <= config_.skinWidth * 1.5) {
        state_.position.y -= snapDist;
        state_.grounded = true;
        state_.groundNormal = probe.castHit.normal;
        state_.groundBody = probe.castHit.body;
        state_.onSlope = (state_.groundNormal.y < 0.999);
        state_.velocity.y = 0.0;
      } else {
        state_.grounded = false;
        state_.onSlope = false;
        state_.groundBody = BodyId::Invalid();
      }
    } else {
      state_.grounded = false;
      state_.onSlope = false;
      state_.groundBody = BodyId::Invalid();
    }
  }

  if (state_.grounded) {
    state_.coyoteTimer = config_.coyoteTimeSeconds;
    state_.jumpActive = false;
    state_.jumpCutApplied = false;
    if (state_.groundBody.isValid()) {
      if (const std::optional<BodyState> groundState = world.bodyState(state_.groundBody);
          groundState.has_value()) {
        state_.lastGroundBodyPosition = groundState->position;
        state_.hasLastGroundBodyPosition = true;
      }
    }
  } else {
    state_.hasLastGroundBodyPosition = false;
    if (state_.velocity.y <= 0.0) {
      state_.jumpActive = false;
    }
  }

  if (state_.attachedBody.isValid() && world.isBodyValid(state_.attachedBody)) {
    (void)world.setBodyTransform(state_.attachedBody, state_.position, 0.0);
  }
}

uint64_t CharacterController2D::stateHash() const {
  uint64_t hash = kFnvOffsetBasis;
  HashFloat(hash, state_.position.x);
  HashFloat(hash, state_.position.y);
  HashFloat(hash, state_.velocity.x);
  HashFloat(hash, state_.velocity.y);
  HashFloat(hash, state_.groundNormal.x);
  HashFloat(hash, state_.groundNormal.y);
  HashBytes(hash, &state_.groundBody.value, sizeof(state_.groundBody.value));
  HashBytes(hash, &state_.attachedBody.value, sizeof(state_.attachedBody.value));
  const uint8_t flags = static_cast<uint8_t>(
      (state_.grounded ? 1U : 0U) | (state_.onSlope ? 2U : 0U) | (state_.hitCeiling ? 4U : 0U) |
      (state_.hitWall ? 8U : 0U) | (state_.jumpedThisStep ? 16U : 0U) |
      (state_.steppedUpThisStep ? 32U : 0U) | (state_.jumpActive ? 64U : 0U) |
      (state_.jumpCutApplied ? 128U : 0U));
  HashBytes(hash, &flags, sizeof(flags));
  HashFloat(hash, state_.coyoteTimer);
  HashFloat(hash, state_.jumpBufferTimer);
  HashFloat(hash, state_.knockbackTimer);
  HashFloat(hash, state_.dropThroughTimer);
  return hash;
}

}  // namespace donner::engine
