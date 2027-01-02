#include "donner/engine/physics2d/PhysicsWorld2D.h"

#include <box2d/box2d.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace donner::engine {

namespace {

constexpr double kMinChainPointSpacing = 0.01;
constexpr uint32_t kSnapshotVersion = 1;
constexpr std::array<uint8_t, 4> kSnapshotMagic = {'D', 'P', '2', 'D'};

constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

bool IsFinite(double v) {
  return std::isfinite(v);
}

bool IsFinite(Vector2d v) {
  return std::isfinite(v.x) && std::isfinite(v.y);
}

b2Vec2 ToB2(Vector2d v) {
  return b2Vec2{static_cast<float>(v.x), static_cast<float>(v.y)};
}

Vector2d FromB2(b2Vec2 v) {
  return Vector2d(static_cast<double>(v.x), static_cast<double>(v.y));
}

b2BodyType ToB2(BodyType type) {
  switch (type) {
    case BodyType::Static: return b2_staticBody;
    case BodyType::Kinematic: return b2_kinematicBody;
    case BodyType::Dynamic: return b2_dynamicBody;
  }
  return b2_dynamicBody;
}

b2Filter ToB2(const CollisionFilter& filter) {
  b2Filter result = b2DefaultFilter();
  result.categoryBits = filter.categoryBits;
  result.maskBits = filter.maskBits;
  result.groupIndex = filter.groupIndex;
  return result;
}

b2QueryFilter ToB2(const QueryFilter& filter) {
  b2QueryFilter result = b2DefaultQueryFilter();
  result.categoryBits = filter.categoryBits;
  result.maskBits = filter.maskBits;
  return result;
}

b2SurfaceMaterial ToB2(const ShapeMaterial& material) {
  b2SurfaceMaterial result = b2DefaultSurfaceMaterial();
  result.friction = static_cast<float>(material.friction);
  result.restitution = static_cast<float>(material.restitution);
  result.rollingResistance = static_cast<float>(material.rollingResistance);
  result.tangentSpeed = static_cast<float>(material.tangentSpeed);
  result.userMaterialId = material.userMaterialId;
  return result;
}

b2ShapeDef ToB2ShapeDef(const ShapeDesc& desc) {
  b2ShapeDef result = b2DefaultShapeDef();
  result.density = static_cast<float>(desc.material.density);
  result.material = ToB2(desc.material);
  result.filter = ToB2(desc.filter);
  result.isSensor = desc.isSensor;
  result.enableSensorEvents = desc.enableSensorEvents;
  result.enableContactEvents = desc.isSensor ? false : desc.enableContactEvents;
  result.enableHitEvents = desc.isSensor ? false : desc.enableHitEvents;
  result.invokeContactCreation = true;
  result.updateBodyMass = true;
  return result;
}

void HashBytes(uint64_t& hash, const void* data, std::size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= static_cast<uint64_t>(bytes[i]);
    hash *= kFnvPrime;
  }
}

void HashUint32(uint64_t& hash, uint32_t value) {
  HashBytes(hash, &value, sizeof(value));
}

void HashUint64(uint64_t& hash, uint64_t value) {
  HashBytes(hash, &value, sizeof(value));
}

void HashUint8(uint64_t& hash, uint8_t value) {
  HashBytes(hash, &value, sizeof(value));
}

void HashFloat(uint64_t& hash, float value) {
  // INVARIANT: Canonicalize signed zero and NaN so identical simulation states hash identically.
  uint32_t bits = 0;
  if (std::isnan(value)) {
    bits = 0x7FC00000U;
  } else if (value == 0.0f) {
    bits = 0U;
  } else {
    bits = std::bit_cast<uint32_t>(value);
  }
  HashUint32(hash, bits);
}

Expected<void, PhysicsError> ValidateWorldConfig(const PhysicsWorldConfig& config) {
  if (!IsFinite(config.gravity) || !IsFinite(config.fixedTimeStep) || config.fixedTimeStep <= 0.0 ||
      config.subStepCount < 1 || config.subStepCount > 64 || !IsFinite(config.hitEventThreshold) ||
      config.hitEventThreshold < 0.0 || !IsFinite(config.restitutionThreshold) ||
      config.restitutionThreshold < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  return {};
}

Expected<void, PhysicsError> ValidateMaterial(const ShapeMaterial& material) {
  if (!IsFinite(material.density) || material.density < 0.0 || !IsFinite(material.friction) ||
      material.friction < 0.0 || !IsFinite(material.restitution) || material.restitution < 0.0 ||
      !IsFinite(material.rollingResistance) || material.rollingResistance < 0.0 ||
      !IsFinite(material.tangentSpeed)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  return {};
}

Expected<void, PhysicsError> ValidateBodyDesc(const BodyDesc& desc) {
  if (!IsFinite(desc.position) || !IsFinite(desc.angle) || !IsFinite(desc.linearVelocity) ||
      !IsFinite(desc.angularVelocity) || !IsFinite(desc.linearDamping) ||
      desc.linearDamping < 0.0 || !IsFinite(desc.angularDamping) || desc.angularDamping < 0.0 ||
      !IsFinite(desc.gravityScale)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  if (desc.massOverride.has_value() &&
      (!IsFinite(*desc.massOverride) || *desc.massOverride <= 0.0)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  if (desc.inertiaOverride.has_value() &&
      (!IsFinite(*desc.inertiaOverride) || *desc.inertiaOverride < 0.0)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  return {};
}

Expected<void, PhysicsError> ValidateCircle(const CircleShape& circle) {
  if (!IsFinite(circle.center) || !IsFinite(circle.radius) || circle.radius <= 0.0) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  return {};
}

Expected<void, PhysicsError> ValidateBox(const BoxShape& box) {
  if (!IsFinite(box.center) || !IsFinite(box.halfWidth) || !IsFinite(box.halfHeight) ||
      !IsFinite(box.angle) || !IsFinite(box.radius) || box.halfWidth <= 0.0 ||
      box.halfHeight <= 0.0 || box.radius < 0.0) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  return {};
}

Expected<void, PhysicsError> ValidateCapsule(const CapsuleShape& capsule) {
  if (!IsFinite(capsule.center1) || !IsFinite(capsule.center2) || !IsFinite(capsule.radius) ||
      capsule.radius <= 0.0) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  return {};
}

Expected<b2Polygon, PhysicsError> BuildB2Polygon(const PolygonShape& polygon) {
  if (!IsFinite(polygon.radius) || polygon.radius < 0.0) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  if (polygon.vertices.size() < 3) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  if (polygon.vertices.size() > PhysicsLimits::kMaxPolygonVertices) {
    return Unexpected(PhysicsError::LimitExceeded);
  }
  std::array<b2Vec2, B2_MAX_POLYGON_VERTICES> pts{};
  for (std::size_t i = 0; i < polygon.vertices.size(); ++i) {
    if (!IsFinite(polygon.vertices[i])) {
      return Unexpected(PhysicsError::InvalidGeometry);
    }
    pts[i] = ToB2(polygon.vertices[i]);
  }
  const b2Hull hull = b2ComputeHull(pts.data(), static_cast<int>(polygon.vertices.size()));
  if (hull.count < 3) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  return b2MakePolygon(&hull, static_cast<float>(polygon.radius));
}

b2Polygon BuildB2Box(const BoxShape& box) {
  const bool hasOffset = box.center.x != 0.0 || box.center.y != 0.0 || box.angle != 0.0;
  const float hw = static_cast<float>(box.halfWidth);
  const float hh = static_cast<float>(box.halfHeight);
  const float radius = static_cast<float>(box.radius);
  if (hasOffset) {
    const b2Rot rot = b2MakeRot(static_cast<float>(box.angle));
    if (radius > 0.0f) {
      return b2MakeOffsetRoundedBox(hw, hh, ToB2(box.center), rot, radius);
    }
    return b2MakeOffsetBox(hw, hh, ToB2(box.center), rot);
  }
  if (radius > 0.0f) {
    return b2MakeRoundedBox(hw, hh, radius);
  }
  return b2MakeBox(hw, hh);
}

Expected<std::vector<b2Vec2>, PhysicsError> PrepareChainPoints(
    const std::vector<Vector2d>& rawPoints, bool isLoop) {
  if (rawPoints.size() > PhysicsLimits::kMaxChainPoints) {
    return Unexpected(PhysicsError::LimitExceeded);
  }
  std::vector<Vector2d> cleaned;
  cleaned.reserve(rawPoints.size());
  const double minDistSq = kMinChainPointSpacing * kMinChainPointSpacing;
  for (const Vector2d& pt : rawPoints) {
    if (!IsFinite(pt)) {
      return Unexpected(PhysicsError::InvalidGeometry);
    }
    if (cleaned.empty() || cleaned.back().distanceSquared(pt) >= minDistSq) {
      cleaned.push_back(pt);
    }
  }
  if (isLoop && cleaned.size() >= 2 &&
      cleaned.front().distanceSquared(cleaned.back()) < minDistSq) {
    cleaned.pop_back();
  }

  if (isLoop) {
    if (cleaned.size() < 3) {
      return Unexpected(PhysicsError::InvalidGeometry);
    }
    if (cleaned.size() == 3) {
      // INVARIANT: Box2D chains require at least 4 points; bisect the longest edge to preserve
      // triangle geometry without changing the collision boundary.
      std::size_t bestEdge = 0;
      double bestLenSq = -1.0;
      for (std::size_t i = 0; i < 3; ++i) {
        const double lenSq = cleaned[i].distanceSquared(cleaned[(i + 1) % 3]);
        if (lenSq > bestLenSq) {
          bestLenSq = lenSq;
          bestEdge = i;
        }
      }
      if (bestLenSq < 4.0 * minDistSq) {
        return Unexpected(PhysicsError::InvalidGeometry);
      }
      const Vector2d mid = (cleaned[bestEdge] + cleaned[(bestEdge + 1) % 3]) * 0.5;
      cleaned.insert(cleaned.begin() + static_cast<std::ptrdiff_t>(bestEdge + 1), mid);
    }
    std::vector<b2Vec2> out;
    out.reserve(cleaned.size());
    for (const Vector2d& pt : cleaned) {
      out.push_back(ToB2(pt));
    }
    return out;
  }

  if (cleaned.size() < 2) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  // INVARIANT: Box2D open chains treat the first and last vertices as non-colliding ghost points,
  // so prepend and append extrapolated ghost vertices to keep every caller segment solid.
  const Vector2d startDir = (cleaned[1] - cleaned[0]).normalize();
  const Vector2d endDir = (cleaned.back() - cleaned[cleaned.size() - 2]).normalize();
  std::vector<b2Vec2> out;
  out.reserve(cleaned.size() + 2);
  out.push_back(ToB2(cleaned.front() - startDir));
  for (const Vector2d& pt : cleaned) {
    out.push_back(ToB2(pt));
  }
  out.push_back(ToB2(cleaned.back() + endDir));
  return out;
}

class BinaryWriter {
public:
  void writeBytes(const void* data, std::size_t size) {
    const auto* ptr = static_cast<const uint8_t*>(data);
    buffer_.insert(buffer_.end(), ptr, ptr + size);
  }

  void writeU8(uint8_t value) { buffer_.push_back(value); }

  void writeBool(bool value) { writeU8(value ? 1U : 0U); }

  void writeU32(uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      buffer_.push_back(static_cast<uint8_t>((value >> (i * 8)) & 0xFFU));
    }
  }

  void writeI32(int32_t value) { writeU32(static_cast<uint32_t>(value)); }

  void writeU64(uint64_t value) {
    for (int i = 0; i < 8; ++i) {
      buffer_.push_back(static_cast<uint8_t>((value >> (i * 8)) & 0xFFU));
    }
  }

  void writeDouble(double value) { writeU64(std::bit_cast<uint64_t>(value)); }

  void writeVec2(Vector2d v) {
    writeDouble(v.x);
    writeDouble(v.y);
  }

  void writeMaterial(const ShapeMaterial& m) {
    writeDouble(m.density);
    writeDouble(m.friction);
    writeDouble(m.restitution);
    writeDouble(m.rollingResistance);
    writeDouble(m.tangentSpeed);
    writeI32(m.userMaterialId);
  }

  void writeFilter(const CollisionFilter& f) {
    writeU64(f.categoryBits);
    writeU64(f.maskBits);
    writeI32(f.groupIndex);
  }

  std::vector<uint8_t> take() { return std::move(buffer_); }

  [[nodiscard]] std::size_t size() const { return buffer_.size(); }

private:
  std::vector<uint8_t> buffer_;
};

class BinaryReader {
public:
  explicit BinaryReader(std::span<const uint8_t> data) : data_(data) {}

  [[nodiscard]] std::size_t remaining() const { return data_.size() - offset_; }

  bool readBytes(void* out, std::size_t size) {
    if (size > remaining()) {
      return false;
    }
    std::memcpy(out, data_.data() + offset_, size);
    offset_ += size;
    return true;
  }

  bool readU8(uint8_t& out) { return readBytes(&out, 1); }

  bool readBool(bool& out) {
    uint8_t raw = 0;
    if (!readU8(raw) || (raw != 0U && raw != 1U)) {
      return false;
    }
    out = (raw == 1U);
    return true;
  }

  bool readU32(uint32_t& out) {
    std::array<uint8_t, 4> bytes{};
    if (!readBytes(bytes.data(), bytes.size())) {
      return false;
    }
    out = static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
          (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
    return true;
  }

  bool readI32(int32_t& out) {
    uint32_t raw = 0;
    if (!readU32(raw)) {
      return false;
    }
    out = static_cast<int32_t>(raw);
    return true;
  }

  bool readU64(uint64_t& out) {
    std::array<uint8_t, 8> bytes{};
    if (!readBytes(bytes.data(), bytes.size())) {
      return false;
    }
    out = 0;
    for (int i = 0; i < 8; ++i) {
      out |= static_cast<uint64_t>(bytes[static_cast<std::size_t>(i)]) << (i * 8);
    }
    return true;
  }

  bool readDouble(double& out) {
    uint64_t raw = 0;
    if (!readU64(raw)) {
      return false;
    }
    out = std::bit_cast<double>(raw);
    return std::isfinite(out);
  }

  bool readVec2(Vector2d& out) { return readDouble(out.x) && readDouble(out.y); }

  bool readMaterial(ShapeMaterial& m) {
    return readDouble(m.density) && readDouble(m.friction) && readDouble(m.restitution) &&
           readDouble(m.rollingResistance) && readDouble(m.tangentSpeed) &&
           readI32(m.userMaterialId) && ValidateMaterial(m).has_value();
  }

  bool readFilter(CollisionFilter& f) {
    return readU64(f.categoryBits) && readU64(f.maskBits) && readI32(f.groupIndex);
  }

private:
  std::span<const uint8_t> data_;
  std::size_t offset_ = 0;
};

struct ShapeLookup {
  BodyId body = BodyId::Invalid();
  ShapeId shape = ShapeId::Invalid();
  ChainId chain = ChainId::Invalid();
  bool isSensor = false;
  bool alive = true;
};

struct BodyEntry {
  BodyId id = BodyId::Invalid();
  b2BodyId b2Id = b2_nullBodyId;
  BodyDesc desc;
  std::vector<ShapeId> shapes;
  std::vector<ChainId> chains;
};

struct ShapeEntry {
  ShapeId id = ShapeId::Invalid();
  BodyId body = BodyId::Invalid();
  b2ShapeId b2Id = b2_nullShapeId;
  ShapeKind kind = ShapeKind::Circle;
  ShapeDesc desc;
  CircleShape circle;
  BoxShape box;
  CapsuleShape capsule;
  PolygonShape polygon;
};

struct ChainEntry {
  ChainId id = ChainId::Invalid();
  BodyId body = BodyId::Invalid();
  std::vector<b2ChainId> b2ChainIds;
  std::vector<uint64_t> segmentShapeKeys;
  ChainDesc desc;
};

struct ContactPairKey {
  uint64_t a = 0;
  uint64_t b = 0;

  bool operator==(const ContactPairKey&) const = default;
};

struct ContactPairKeyHash {
  std::size_t operator()(const ContactPairKey& key) const {
    return std::hash<uint64_t>{}(key.a) ^ (std::hash<uint64_t>{}(key.b) * 0x9E3779B97F4A7C15ULL);
  }
};

ContactPairKey MakePairKey(uint64_t keyA, uint64_t keyB) {
  return keyA <= keyB ? ContactPairKey{keyA, keyB} : ContactPairKey{keyB, keyA};
}

struct ImpulseTotals {
  double normalImpulse = 0.0;
  double tangentImpulse = 0.0;
};

}  // namespace

Expected<std::vector<uint8_t>, PhysicsError> SerializeSnapshot(const PhysicsSnapshot& snapshot) {
  if (!ValidateWorldConfig(snapshot.config).has_value() || !IsFinite(snapshot.accumulator) ||
      snapshot.accumulator < 0.0) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  if (snapshot.bodies.size() > PhysicsLimits::kMaxBodies ||
      snapshot.shapes.size() > PhysicsLimits::kMaxTotalShapes ||
      snapshot.chains.size() > PhysicsLimits::kMaxTotalShapes) {
    return Unexpected(PhysicsError::LimitExceeded);
  }

  BinaryWriter writer;
  writer.writeBytes(kSnapshotMagic.data(), kSnapshotMagic.size());
  writer.writeU32(kSnapshotVersion);

  writer.writeVec2(snapshot.config.gravity);
  writer.writeDouble(snapshot.config.fixedTimeStep);
  writer.writeI32(snapshot.config.subStepCount);
  writer.writeDouble(snapshot.config.hitEventThreshold);
  writer.writeDouble(snapshot.config.restitutionThreshold);
  writer.writeBool(snapshot.config.enableSleep);
  writer.writeBool(snapshot.config.enableContinuous);

  writer.writeU64(snapshot.stepCount);
  writer.writeDouble(snapshot.accumulator);
  writer.writeU32(snapshot.nextBodyId);
  writer.writeU32(snapshot.nextShapeId);
  writer.writeU32(snapshot.nextChainId);

  writer.writeU32(static_cast<uint32_t>(snapshot.bodies.size()));
  for (const PhysicsSnapshot::BodyRecord& body : snapshot.bodies) {
    if (!ValidateBodyDesc(body.desc).has_value()) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    writer.writeU32(body.id.value);
    writer.writeU8(static_cast<uint8_t>(body.desc.type));
    writer.writeVec2(body.desc.position);
    writer.writeDouble(body.desc.angle);
    writer.writeVec2(body.desc.linearVelocity);
    writer.writeDouble(body.desc.angularVelocity);
    writer.writeDouble(body.desc.linearDamping);
    writer.writeDouble(body.desc.angularDamping);
    writer.writeDouble(body.desc.gravityScale);
    writer.writeBool(body.desc.fixedRotation);
    writer.writeBool(body.desc.isBullet);
    writer.writeBool(body.desc.allowSleep);
    writer.writeBool(body.desc.enabled);
    writer.writeBool(body.awake);
    writer.writeBool(body.hasExactRotation);
    if (body.hasExactRotation) {
      writer.writeDouble(body.rotCos);
      writer.writeDouble(body.rotSin);
    }
    writer.writeBool(body.desc.massOverride.has_value());
    if (body.desc.massOverride.has_value()) {
      writer.writeDouble(*body.desc.massOverride);
    }
    writer.writeBool(body.desc.inertiaOverride.has_value());
    if (body.desc.inertiaOverride.has_value()) {
      writer.writeDouble(*body.desc.inertiaOverride);
    }
    writer.writeU64(body.desc.userTag);
  }

  writer.writeU32(static_cast<uint32_t>(snapshot.shapes.size()));
  for (const PhysicsSnapshot::ShapeRecord& shape : snapshot.shapes) {
    writer.writeU32(shape.id.value);
    writer.writeU32(shape.body.value);
    writer.writeU8(static_cast<uint8_t>(shape.kind));
    writer.writeMaterial(shape.desc.material);
    writer.writeFilter(shape.desc.filter);
    writer.writeBool(shape.desc.isSensor);
    writer.writeBool(shape.desc.enableContactEvents);
    writer.writeBool(shape.desc.enableHitEvents);
    writer.writeBool(shape.desc.enableSensorEvents);
    writer.writeU64(shape.desc.userTag);

    switch (shape.kind) {
      case ShapeKind::Circle:
        writer.writeVec2(shape.circle.center);
        writer.writeDouble(shape.circle.radius);
        break;
      case ShapeKind::Box:
        writer.writeDouble(shape.box.halfWidth);
        writer.writeDouble(shape.box.halfHeight);
        writer.writeVec2(shape.box.center);
        writer.writeDouble(shape.box.angle);
        writer.writeDouble(shape.box.radius);
        break;
      case ShapeKind::Capsule:
        writer.writeVec2(shape.capsule.center1);
        writer.writeVec2(shape.capsule.center2);
        writer.writeDouble(shape.capsule.radius);
        break;
      case ShapeKind::Polygon:
        if (shape.polygon.vertices.size() > PhysicsLimits::kMaxPolygonVertices) {
          return Unexpected(PhysicsError::LimitExceeded);
        }
        writer.writeU32(static_cast<uint32_t>(shape.polygon.vertices.size()));
        for (const Vector2d& v : shape.polygon.vertices) {
          writer.writeVec2(v);
        }
        writer.writeDouble(shape.polygon.radius);
        break;
      case ShapeKind::Chain: return Unexpected(PhysicsError::InvalidSnapshot);
    }
  }

  writer.writeU32(static_cast<uint32_t>(snapshot.chains.size()));
  for (const PhysicsSnapshot::ChainRecord& chain : snapshot.chains) {
    if (chain.desc.points.size() > PhysicsLimits::kMaxChainPoints) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    writer.writeU32(chain.id.value);
    writer.writeU32(chain.body.value);
    writer.writeBool(chain.desc.isLoop);
    writer.writeBool(chain.desc.twoSided);
    writer.writeMaterial(chain.desc.material);
    writer.writeFilter(chain.desc.filter);
    writer.writeBool(chain.desc.enableSensorEvents);
    writer.writeU64(chain.desc.userTag);
    writer.writeU32(static_cast<uint32_t>(chain.desc.points.size()));
    for (const Vector2d& pt : chain.desc.points) {
      writer.writeVec2(pt);
    }
    if (writer.size() > PhysicsLimits::kMaxSnapshotBytes) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
  }

  if (writer.size() > PhysicsLimits::kMaxSnapshotBytes) {
    return Unexpected(PhysicsError::LimitExceeded);
  }
  return writer.take();
}

Expected<PhysicsSnapshot, PhysicsError> DeserializeSnapshot(std::span<const uint8_t> bytes) {
  if (bytes.size() > PhysicsLimits::kMaxSnapshotBytes) {
    return Unexpected(PhysicsError::LimitExceeded);
  }

  BinaryReader reader(bytes);
  std::array<uint8_t, 4> magic{};
  uint32_t version = 0;
  if (!reader.readBytes(magic.data(), magic.size()) || magic != kSnapshotMagic ||
      !reader.readU32(version) || version != kSnapshotVersion) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }

  PhysicsSnapshot snapshot;
  if (!reader.readVec2(snapshot.config.gravity) ||
      !reader.readDouble(snapshot.config.fixedTimeStep) ||
      !reader.readI32(snapshot.config.subStepCount) ||
      !reader.readDouble(snapshot.config.hitEventThreshold) ||
      !reader.readDouble(snapshot.config.restitutionThreshold) ||
      !reader.readBool(snapshot.config.enableSleep) ||
      !reader.readBool(snapshot.config.enableContinuous) ||
      !ValidateWorldConfig(snapshot.config).has_value()) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }

  if (!reader.readU64(snapshot.stepCount) || !reader.readDouble(snapshot.accumulator) ||
      snapshot.accumulator < 0.0 || !reader.readU32(snapshot.nextBodyId) ||
      !reader.readU32(snapshot.nextShapeId) || !reader.readU32(snapshot.nextChainId) ||
      snapshot.nextBodyId == 0 || snapshot.nextShapeId == 0 || snapshot.nextChainId == 0) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }

  uint32_t bodyCount = 0;
  if (!reader.readU32(bodyCount)) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  // INVARIANT: Validate untrusted counts and minimum byte size before reserving memory.
  if (bodyCount > PhysicsLimits::kMaxBodies) {
    return Unexpected(PhysicsError::LimitExceeded);
  }
  if (static_cast<std::size_t>(bodyCount) * 80 > reader.remaining()) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  snapshot.bodies.reserve(bodyCount);
  for (uint32_t i = 0; i < bodyCount; ++i) {
    PhysicsSnapshot::BodyRecord rec;
    uint8_t typeRaw = 0;
    bool hasExactRotation = false;
    bool hasMass = false;
    bool hasInertia = false;
    if (!reader.readU32(rec.id.value) || !rec.id.isValid() || rec.id.value >= snapshot.nextBodyId ||
        !reader.readU8(typeRaw) || typeRaw > static_cast<uint8_t>(BodyType::Dynamic) ||
        !reader.readVec2(rec.desc.position) || !reader.readDouble(rec.desc.angle) ||
        !reader.readVec2(rec.desc.linearVelocity) || !reader.readDouble(rec.desc.angularVelocity) ||
        !reader.readDouble(rec.desc.linearDamping) || !reader.readDouble(rec.desc.angularDamping) ||
        !reader.readDouble(rec.desc.gravityScale) || !reader.readBool(rec.desc.fixedRotation) ||
        !reader.readBool(rec.desc.isBullet) || !reader.readBool(rec.desc.allowSleep) ||
        !reader.readBool(rec.desc.enabled) || !reader.readBool(rec.awake) ||
        !reader.readBool(hasExactRotation)) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    rec.hasExactRotation = hasExactRotation;
    if (hasExactRotation) {
      if (!reader.readDouble(rec.rotCos) || !reader.readDouble(rec.rotSin)) {
        return Unexpected(PhysicsError::InvalidSnapshot);
      }
      const double normSq = rec.rotCos * rec.rotCos + rec.rotSin * rec.rotSin;
      if (normSq < 0.99 || normSq > 1.01) {
        return Unexpected(PhysicsError::InvalidSnapshot);
      }
    }
    if (!reader.readBool(hasMass)) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    rec.desc.type = static_cast<BodyType>(typeRaw);
    if (hasMass) {
      double mass = 0.0;
      if (!reader.readDouble(mass)) {
        return Unexpected(PhysicsError::InvalidSnapshot);
      }
      rec.desc.massOverride = mass;
    }
    if (!reader.readBool(hasInertia)) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    if (hasInertia) {
      double inertia = 0.0;
      if (!reader.readDouble(inertia)) {
        return Unexpected(PhysicsError::InvalidSnapshot);
      }
      rec.desc.inertiaOverride = inertia;
    }
    if (!reader.readU64(rec.desc.userTag) || !ValidateBodyDesc(rec.desc).has_value()) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    snapshot.bodies.push_back(rec);
  }

  uint32_t shapeCount = 0;
  if (!reader.readU32(shapeCount)) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  if (shapeCount > PhysicsLimits::kMaxTotalShapes) {
    return Unexpected(PhysicsError::LimitExceeded);
  }
  if (static_cast<std::size_t>(shapeCount) * 64 > reader.remaining()) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  snapshot.shapes.reserve(shapeCount);
  for (uint32_t i = 0; i < shapeCount; ++i) {
    PhysicsSnapshot::ShapeRecord rec;
    uint8_t kindRaw = 0;
    if (!reader.readU32(rec.id.value) || !rec.id.isValid() ||
        rec.id.value >= snapshot.nextShapeId || !reader.readU32(rec.body.value) ||
        !rec.body.isValid() || !reader.readU8(kindRaw) ||
        kindRaw >= static_cast<uint8_t>(ShapeKind::Chain) ||
        !reader.readMaterial(rec.desc.material) || !reader.readFilter(rec.desc.filter) ||
        !reader.readBool(rec.desc.isSensor) || !reader.readBool(rec.desc.enableContactEvents) ||
        !reader.readBool(rec.desc.enableHitEvents) ||
        !reader.readBool(rec.desc.enableSensorEvents) || !reader.readU64(rec.desc.userTag)) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    rec.kind = static_cast<ShapeKind>(kindRaw);
    switch (rec.kind) {
      case ShapeKind::Circle:
        if (!reader.readVec2(rec.circle.center) || !reader.readDouble(rec.circle.radius) ||
            !ValidateCircle(rec.circle).has_value()) {
          return Unexpected(PhysicsError::InvalidSnapshot);
        }
        break;
      case ShapeKind::Box:
        if (!reader.readDouble(rec.box.halfWidth) || !reader.readDouble(rec.box.halfHeight) ||
            !reader.readVec2(rec.box.center) || !reader.readDouble(rec.box.angle) ||
            !reader.readDouble(rec.box.radius) || !ValidateBox(rec.box).has_value()) {
          return Unexpected(PhysicsError::InvalidSnapshot);
        }
        break;
      case ShapeKind::Capsule:
        if (!reader.readVec2(rec.capsule.center1) || !reader.readVec2(rec.capsule.center2) ||
            !reader.readDouble(rec.capsule.radius) || !ValidateCapsule(rec.capsule).has_value()) {
          return Unexpected(PhysicsError::InvalidSnapshot);
        }
        break;
      case ShapeKind::Polygon: {
        uint32_t vertCount = 0;
        if (!reader.readU32(vertCount)) {
          return Unexpected(PhysicsError::InvalidSnapshot);
        }
        if (vertCount > PhysicsLimits::kMaxPolygonVertices) {
          return Unexpected(PhysicsError::LimitExceeded);
        }
        if (vertCount < 3 || static_cast<std::size_t>(vertCount) * 16 > reader.remaining()) {
          return Unexpected(PhysicsError::InvalidSnapshot);
        }
        rec.polygon.vertices.resize(vertCount);
        for (uint32_t v = 0; v < vertCount; ++v) {
          if (!reader.readVec2(rec.polygon.vertices[v])) {
            return Unexpected(PhysicsError::InvalidSnapshot);
          }
        }
        if (!reader.readDouble(rec.polygon.radius) || !BuildB2Polygon(rec.polygon).has_value()) {
          return Unexpected(PhysicsError::InvalidSnapshot);
        }
        break;
      }
      case ShapeKind::Chain: return Unexpected(PhysicsError::InvalidSnapshot);
    }
    snapshot.shapes.push_back(std::move(rec));
  }

  uint32_t chainCount = 0;
  if (!reader.readU32(chainCount)) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  if (chainCount > PhysicsLimits::kMaxTotalShapes) {
    return Unexpected(PhysicsError::LimitExceeded);
  }
  if (static_cast<std::size_t>(chainCount) * 64 > reader.remaining()) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  snapshot.chains.reserve(chainCount);
  for (uint32_t i = 0; i < chainCount; ++i) {
    PhysicsSnapshot::ChainRecord rec;
    uint32_t pointCount = 0;
    if (!reader.readU32(rec.id.value) || !rec.id.isValid() ||
        rec.id.value >= snapshot.nextChainId || !reader.readU32(rec.body.value) ||
        !rec.body.isValid() || !reader.readBool(rec.desc.isLoop) ||
        !reader.readBool(rec.desc.twoSided) || !reader.readMaterial(rec.desc.material) ||
        !reader.readFilter(rec.desc.filter) || !reader.readBool(rec.desc.enableSensorEvents) ||
        !reader.readU64(rec.desc.userTag) || !reader.readU32(pointCount)) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    if (pointCount > PhysicsLimits::kMaxChainPoints) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    if (static_cast<std::size_t>(pointCount) * 16 > reader.remaining()) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    rec.desc.points.resize(pointCount);
    for (uint32_t p = 0; p < pointCount; ++p) {
      if (!reader.readVec2(rec.desc.points[p])) {
        return Unexpected(PhysicsError::InvalidSnapshot);
      }
    }
    if (!PrepareChainPoints(rec.desc.points, rec.desc.isLoop).has_value()) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    snapshot.chains.push_back(std::move(rec));
  }

  if (reader.remaining() != 0) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  return snapshot;
}

struct PhysicsWorld2D::Impl {
  PhysicsWorldConfig config;
  b2WorldId worldId = b2_nullWorldId;
  uint64_t stepCount = 0;
  double accumulator = 0.0;
  uint32_t nextBodyId = 1;
  uint32_t nextShapeId = 1;
  uint32_t nextChainId = 1;

  std::map<BodyId, BodyEntry> bodies;
  std::map<ShapeId, ShapeEntry> shapes;
  std::map<ChainId, ChainEntry> chains;
  std::unordered_map<uint64_t, ShapeLookup> shapeLookup;

  std::vector<ContactBeginEvent> contactBeginEvents;
  std::vector<ContactEndEvent> contactEndEvents;
  std::vector<ContactHitEvent> contactHitEvents;
  std::vector<SensorBeginEvent> sensorBeginEvents;
  std::vector<SensorEndEvent> sensorEndEvents;

  explicit Impl(const PhysicsWorldConfig& cfg) : config(cfg) { createB2World(); }

  ~Impl() { destroyB2World(); }

  void createB2World() {
    b2WorldDef def = b2DefaultWorldDef();
    def.gravity = ToB2(config.gravity);
    def.hitEventThreshold = static_cast<float>(config.hitEventThreshold);
    def.restitutionThreshold = static_cast<float>(config.restitutionThreshold);
    def.enableSleep = config.enableSleep;
    def.enableContinuous = config.enableContinuous;
    // INVARIANT: Single-threaded stepping keeps Box2D island solve order deterministic.
    def.workerCount = 1;
    def.enqueueTask = nullptr;
    def.finishTask = nullptr;
    worldId = b2CreateWorld(&def);
  }

  void destroyB2World() {
    if (b2World_IsValid(worldId)) {
      b2DestroyWorld(worldId);
      worldId = b2_nullWorldId;
    }
  }

  void applyMassOverrideIfNeeded(BodyEntry& entry) {
    if (entry.desc.type != BodyType::Dynamic || !entry.desc.massOverride.has_value()) {
      return;
    }
    const float targetMass = static_cast<float>(*entry.desc.massOverride);
    b2MassData current = b2Body_GetMassData(entry.b2Id);
    b2MassData massData = current;
    massData.mass = targetMass;
    if (entry.desc.inertiaOverride.has_value()) {
      massData.rotationalInertia = static_cast<float>(*entry.desc.inertiaOverride);
    } else if (entry.desc.fixedRotation) {
      massData.rotationalInertia = 0.0f;
    } else if (current.mass > 1e-6f && current.rotationalInertia > 0.0f) {
      massData.rotationalInertia = current.rotationalInertia * (targetMass / current.mass);
    } else {
      massData.rotationalInertia = 0.5f * targetMass;
    }
    b2Body_SetMassData(entry.b2Id, massData);
  }

  Expected<BodyId, PhysicsError> createBodyWithId(
      BodyId id, const BodyDesc& desc, bool awake,
      std::optional<b2Rot> exactRotation = std::nullopt) {
    if (bodies.size() >= PhysicsLimits::kMaxBodies) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    if (!ValidateBodyDesc(desc).has_value()) {
      return Unexpected(PhysicsError::InvalidArgument);
    }
    if (bodies.contains(id)) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }

    b2BodyDef def = b2DefaultBodyDef();
    def.type = ToB2(desc.type);
    def.position = ToB2(desc.position);
    def.rotation =
        exactRotation.has_value() ? *exactRotation : b2MakeRot(static_cast<float>(desc.angle));
    def.linearVelocity = ToB2(desc.linearVelocity);
    def.angularVelocity = static_cast<float>(desc.angularVelocity);
    def.linearDamping = static_cast<float>(desc.linearDamping);
    def.angularDamping = static_cast<float>(desc.angularDamping);
    def.gravityScale = static_cast<float>(desc.gravityScale);
    def.fixedRotation = desc.fixedRotation;
    def.isBullet = desc.isBullet;
    def.enableSleep = desc.allowSleep;
    def.isAwake = awake;
    def.isEnabled = desc.enabled;

    BodyEntry entry;
    entry.id = id;
    entry.b2Id = b2CreateBody(worldId, &def);
    entry.desc = desc;
    applyMassOverrideIfNeeded(entry);
    bodies.emplace(id, std::move(entry));
    return id;
  }

  Expected<ShapeId, PhysicsError> addShapeWithId(ShapeId shapeId, BodyId bodyId, ShapeKind kind,
                                                 const ShapeDesc& desc, const CircleShape* circle,
                                                 const BoxShape* box, const CapsuleShape* capsule,
                                                 const PolygonShape* polygon) {
    auto bodyIt = bodies.find(bodyId);
    if (bodyIt == bodies.end()) {
      return Unexpected(PhysicsError::InvalidBody);
    }
    if (shapes.size() >= PhysicsLimits::kMaxTotalShapes ||
        bodyIt->second.shapes.size() >= PhysicsLimits::kMaxShapesPerBody) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    if (!ValidateMaterial(desc.material).has_value()) {
      return Unexpected(PhysicsError::InvalidArgument);
    }

    b2ShapeDef b2Def = ToB2ShapeDef(desc);
    b2ShapeId b2Id = b2_nullShapeId;
    ShapeEntry entry;
    entry.id = shapeId;
    entry.body = bodyId;
    entry.kind = kind;
    entry.desc = desc;

    switch (kind) {
      case ShapeKind::Circle: {
        if (circle == nullptr || !ValidateCircle(*circle).has_value()) {
          return Unexpected(PhysicsError::InvalidGeometry);
        }
        b2Circle b2c{ToB2(circle->center), static_cast<float>(circle->radius)};
        b2Id = b2CreateCircleShape(bodyIt->second.b2Id, &b2Def, &b2c);
        entry.circle = *circle;
        break;
      }
      case ShapeKind::Box: {
        if (box == nullptr || !ValidateBox(*box).has_value()) {
          return Unexpected(PhysicsError::InvalidGeometry);
        }
        const b2Polygon b2p = BuildB2Box(*box);
        b2Id = b2CreatePolygonShape(bodyIt->second.b2Id, &b2Def, &b2p);
        entry.box = *box;
        break;
      }
      case ShapeKind::Capsule: {
        if (capsule == nullptr || !ValidateCapsule(*capsule).has_value()) {
          return Unexpected(PhysicsError::InvalidGeometry);
        }
        b2Capsule b2c{ToB2(capsule->center1), ToB2(capsule->center2),
                      static_cast<float>(capsule->radius)};
        b2Id = b2CreateCapsuleShape(bodyIt->second.b2Id, &b2Def, &b2c);
        entry.capsule = *capsule;
        break;
      }
      case ShapeKind::Polygon: {
        if (polygon == nullptr) {
          return Unexpected(PhysicsError::InvalidGeometry);
        }
        Expected<b2Polygon, PhysicsError> b2p = BuildB2Polygon(*polygon);
        if (!b2p.has_value()) {
          return Unexpected(b2p.error());
        }
        b2Id = b2CreatePolygonShape(bodyIt->second.b2Id, &b2Def, &b2p.value());
        entry.polygon = *polygon;
        break;
      }
      case ShapeKind::Chain: return Unexpected(PhysicsError::InvalidArgument);
    }

    entry.b2Id = b2Id;
    const uint64_t key = b2StoreShapeId(b2Id);
    shapeLookup[key] = ShapeLookup{bodyId, shapeId, ChainId::Invalid(), desc.isSensor, true};
    shapes.emplace(shapeId, std::move(entry));
    bodyIt->second.shapes.push_back(shapeId);
    applyMassOverrideIfNeeded(bodyIt->second);
    return shapeId;
  }

  Expected<ChainId, PhysicsError> addChainWithId(ChainId chainId, BodyId bodyId,
                                                 const ChainDesc& chain) {
    auto bodyIt = bodies.find(bodyId);
    if (bodyIt == bodies.end()) {
      return Unexpected(PhysicsError::InvalidBody);
    }
    if (chains.size() >= PhysicsLimits::kMaxTotalShapes ||
        bodyIt->second.chains.size() >= PhysicsLimits::kMaxShapesPerBody) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    if (!ValidateMaterial(chain.material).has_value()) {
      return Unexpected(PhysicsError::InvalidArgument);
    }

    Expected<std::vector<b2Vec2>, PhysicsError> forwardPts =
        PrepareChainPoints(chain.points, chain.isLoop);
    if (!forwardPts.has_value()) {
      return Unexpected(forwardPts.error());
    }

    b2SurfaceMaterial material = ToB2(chain.material);
    auto createOneChain = [&](const std::vector<b2Vec2>& pts) -> b2ChainId {
      b2ChainDef def = b2DefaultChainDef();
      def.points = pts.data();
      def.count = static_cast<int>(pts.size());
      def.materials = &material;
      def.materialCount = 1;
      def.filter = ToB2(chain.filter);
      def.isLoop = chain.isLoop;
      def.enableSensorEvents = chain.enableSensorEvents;
      return b2CreateChain(bodyIt->second.b2Id, &def);
    };

    ChainEntry entry;
    entry.id = chainId;
    entry.body = bodyId;
    entry.desc = chain;
    entry.b2ChainIds.push_back(createOneChain(forwardPts.value()));

    if (chain.twoSided) {
      std::vector<b2Vec2> reversedPts = forwardPts.value();
      std::reverse(reversedPts.begin(), reversedPts.end());
      entry.b2ChainIds.push_back(createOneChain(reversedPts));
    }

    for (b2ChainId cid : entry.b2ChainIds) {
      const int segCount = b2Chain_GetSegmentCount(cid);
      if (segCount > 0) {
        std::vector<b2ShapeId> segs(static_cast<std::size_t>(segCount));
        const int actual = b2Chain_GetSegments(cid, segs.data(), segCount);
        for (int i = 0; i < actual; ++i) {
          b2Shape_EnableContactEvents(segs[static_cast<std::size_t>(i)], true);
          b2Shape_EnableHitEvents(segs[static_cast<std::size_t>(i)], true);
          const uint64_t key = b2StoreShapeId(segs[static_cast<std::size_t>(i)]);
          shapeLookup[key] = ShapeLookup{bodyId, ShapeId::Invalid(), chainId, false, true};
          entry.segmentShapeKeys.push_back(key);
        }
      }
    }

    chains.emplace(chainId, std::move(entry));
    bodyIt->second.chains.push_back(chainId);
    return chainId;
  }

  void clearEvents() {
    contactBeginEvents.clear();
    contactEndEvents.clear();
    contactHitEvents.clear();
    sensorBeginEvents.clear();
    sensorEndEvents.clear();
  }

  void pruneDeadShapeLookups() {
    for (auto it = shapeLookup.begin(); it != shapeLookup.end();) {
      if (!it->second.alive) {
        it = shapeLookup.erase(it);
      } else {
        ++it;
      }
    }
  }

  ShapeLookup resolveShape(b2ShapeId id) const {
    const auto it = shapeLookup.find(b2StoreShapeId(id));
    if (it != shapeLookup.end()) {
      return it->second;
    }
    return ShapeLookup{};
  }

  void appendStepEvents() {
    const b2ContactEvents ce = b2World_GetContactEvents(worldId);
    const b2SensorEvents se = b2World_GetSensorEvents(worldId);

    std::unordered_map<ContactPairKey, ImpulseTotals, ContactPairKeyHash> pairImpulses;
    auto harvestImpulsesForShape = [&](b2ShapeId shapeId) {
      if (!b2Shape_IsValid(shapeId)) {
        return;
      }
      const int cap = b2Shape_GetContactCapacity(shapeId);
      if (cap <= 0) {
        return;
      }
      std::vector<b2ContactData> contacts(static_cast<std::size_t>(cap));
      const int count = b2Shape_GetContactData(shapeId, contacts.data(), cap);
      for (int i = 0; i < count; ++i) {
        const b2ContactData& cd = contacts[static_cast<std::size_t>(i)];
        const ContactPairKey pairKey =
            MakePairKey(b2StoreShapeId(cd.shapeIdA), b2StoreShapeId(cd.shapeIdB));
        ImpulseTotals totals;
        for (int p = 0; p < cd.manifold.pointCount; ++p) {
          const b2ManifoldPoint& mp = cd.manifold.points[p];
          // INVARIANT: Use normalImpulse rather than totalNormalImpulse because Box2D accumulates
          // totalNormalImpulse across both biased and relaxation passes.
          totals.normalImpulse += std::abs(static_cast<double>(mp.normalImpulse));
          totals.tangentImpulse += std::abs(static_cast<double>(mp.tangentImpulse));
        }
        auto existing = pairImpulses.find(pairKey);
        if (existing == pairImpulses.end() ||
            totals.normalImpulse > existing->second.normalImpulse) {
          pairImpulses[pairKey] = totals;
        }
      }
    };

    for (int i = 0; i < ce.beginCount; ++i) {
      harvestImpulsesForShape(ce.beginEvents[i].shapeIdA);
      harvestImpulsesForShape(ce.beginEvents[i].shapeIdB);
    }
    for (int i = 0; i < ce.hitCount; ++i) {
      harvestImpulsesForShape(ce.hitEvents[i].shapeIdA);
      harvestImpulsesForShape(ce.hitEvents[i].shapeIdB);
    }

    auto estimateFallbackImpulse = [&](b2ShapeId a, b2ShapeId b, double approachSpeed) -> double {
      if (!b2Shape_IsValid(a) || !b2Shape_IsValid(b) || approachSpeed <= 0.0) {
        return 0.0;
      }
      const b2BodyId bodyA = b2Shape_GetBody(a);
      const b2BodyId bodyB = b2Shape_GetBody(b);
      const double massA = static_cast<double>(b2Body_GetMass(bodyA));
      const double massB = static_cast<double>(b2Body_GetMass(bodyB));
      const double invMassA = massA > 0.0 ? 1.0 / massA : 0.0;
      const double invMassB = massB > 0.0 ? 1.0 / massB : 0.0;
      const double invMassSum = invMassA + invMassB;
      if (invMassSum <= 0.0) {
        return 0.0;
      }
      const double restitution = std::max(static_cast<double>(b2Shape_GetRestitution(a)),
                                          static_cast<double>(b2Shape_GetRestitution(b)));
      const double e = (approachSpeed >= config.restitutionThreshold) ? restitution : 0.0;
      return (1.0 + e) * approachSpeed / invMassSum;
    };

    std::vector<ContactBeginEvent> stepBegins;
    stepBegins.reserve(static_cast<std::size_t>(ce.beginCount));
    for (int i = 0; i < ce.beginCount; ++i) {
      const b2ContactBeginTouchEvent& ev = ce.beginEvents[i];
      ShapeLookup a = resolveShape(ev.shapeIdA);
      ShapeLookup b = resolveShape(ev.shapeIdB);
      Vector2d normal = FromB2(ev.manifold.normal);
      Vector2d point = Vector2d::Zero();
      if (ev.manifold.pointCount > 0) {
        for (int p = 0; p < ev.manifold.pointCount; ++p) {
          point += FromB2(ev.manifold.points[p].point);
        }
        point /= static_cast<double>(ev.manifold.pointCount);
      }
      if (std::tie(a.body, a.shape) > std::tie(b.body, b.shape)) {
        std::swap(a, b);
        normal = -normal;
      }
      const ContactPairKey pairKey =
          MakePairKey(b2StoreShapeId(ev.shapeIdA), b2StoreShapeId(ev.shapeIdB));
      ImpulseTotals totals;
      if (const auto it = pairImpulses.find(pairKey); it != pairImpulses.end()) {
        totals = it->second;
      }
      stepBegins.push_back(ContactBeginEvent{a.body, b.body, a.shape, b.shape, point, normal,
                                             totals.normalImpulse, totals.tangentImpulse});
    }
    std::sort(stepBegins.begin(), stepBegins.end(),
              [](const ContactBeginEvent& lhs, const ContactBeginEvent& rhs) {
                return std::tie(lhs.bodyA, lhs.shapeA, lhs.bodyB, lhs.shapeB) <
                       std::tie(rhs.bodyA, rhs.shapeA, rhs.bodyB, rhs.shapeB);
              });
    contactBeginEvents.insert(contactBeginEvents.end(), stepBegins.begin(), stepBegins.end());

    std::vector<ContactEndEvent> stepEnds;
    stepEnds.reserve(static_cast<std::size_t>(ce.endCount));
    for (int i = 0; i < ce.endCount; ++i) {
      const b2ContactEndTouchEvent& ev = ce.endEvents[i];
      ShapeLookup a = resolveShape(ev.shapeIdA);
      ShapeLookup b = resolveShape(ev.shapeIdB);
      if (std::tie(a.body, a.shape) > std::tie(b.body, b.shape)) {
        std::swap(a, b);
      }
      stepEnds.push_back(ContactEndEvent{a.body, b.body, a.shape, b.shape});
    }
    std::sort(stepEnds.begin(), stepEnds.end(),
              [](const ContactEndEvent& lhs, const ContactEndEvent& rhs) {
                return std::tie(lhs.bodyA, lhs.shapeA, lhs.bodyB, lhs.shapeB) <
                       std::tie(rhs.bodyA, rhs.shapeA, rhs.bodyB, rhs.shapeB);
              });
    contactEndEvents.insert(contactEndEvents.end(), stepEnds.begin(), stepEnds.end());

    std::vector<ContactHitEvent> stepHits;
    stepHits.reserve(static_cast<std::size_t>(ce.hitCount));
    for (int i = 0; i < ce.hitCount; ++i) {
      const b2ContactHitEvent& ev = ce.hitEvents[i];
      ShapeLookup a = resolveShape(ev.shapeIdA);
      ShapeLookup b = resolveShape(ev.shapeIdB);
      Vector2d normal = FromB2(ev.normal);
      if (std::tie(a.body, a.shape) > std::tie(b.body, b.shape)) {
        std::swap(a, b);
        normal = -normal;
      }
      const double approachSpeed = static_cast<double>(ev.approachSpeed);
      const ContactPairKey pairKey =
          MakePairKey(b2StoreShapeId(ev.shapeIdA), b2StoreShapeId(ev.shapeIdB));
      ImpulseTotals totals;
      if (const auto it = pairImpulses.find(pairKey); it != pairImpulses.end()) {
        totals = it->second;
      }
      const double fallbackImpulse =
          estimateFallbackImpulse(ev.shapeIdA, ev.shapeIdB, approachSpeed);
      if (fallbackImpulse > totals.normalImpulse) {
        totals.normalImpulse = fallbackImpulse;
      }
      stepHits.push_back(ContactHitEvent{a.body, b.body, a.shape, b.shape, FromB2(ev.point), normal,
                                         approachSpeed, totals.normalImpulse,
                                         totals.tangentImpulse});
    }
    std::sort(stepHits.begin(), stepHits.end(),
              [](const ContactHitEvent& lhs, const ContactHitEvent& rhs) {
                return std::tie(lhs.bodyA, lhs.shapeA, lhs.bodyB, lhs.shapeB) <
                       std::tie(rhs.bodyA, rhs.shapeA, rhs.bodyB, rhs.shapeB);
              });
    contactHitEvents.insert(contactHitEvents.end(), stepHits.begin(), stepHits.end());

    std::vector<SensorBeginEvent> stepSensorBegins;
    stepSensorBegins.reserve(static_cast<std::size_t>(se.beginCount));
    for (int i = 0; i < se.beginCount; ++i) {
      const b2SensorBeginTouchEvent& ev = se.beginEvents[i];
      const ShapeLookup sensor = resolveShape(ev.sensorShapeId);
      const ShapeLookup visitor = resolveShape(ev.visitorShapeId);
      stepSensorBegins.push_back(
          SensorBeginEvent{sensor.body, sensor.shape, visitor.body, visitor.shape});
    }
    std::sort(stepSensorBegins.begin(), stepSensorBegins.end(),
              [](const SensorBeginEvent& lhs, const SensorBeginEvent& rhs) {
                return std::tie(lhs.sensorBody, lhs.sensorShape, lhs.visitorBody,
                                lhs.visitorShape) <
                       std::tie(rhs.sensorBody, rhs.sensorShape, rhs.visitorBody, rhs.visitorShape);
              });
    sensorBeginEvents.insert(sensorBeginEvents.end(), stepSensorBegins.begin(),
                             stepSensorBegins.end());

    std::vector<SensorEndEvent> stepSensorEnds;
    stepSensorEnds.reserve(static_cast<std::size_t>(se.endCount));
    for (int i = 0; i < se.endCount; ++i) {
      const b2SensorEndTouchEvent& ev = se.endEvents[i];
      const ShapeLookup sensor = resolveShape(ev.sensorShapeId);
      const ShapeLookup visitor = resolveShape(ev.visitorShapeId);
      stepSensorEnds.push_back(
          SensorEndEvent{sensor.body, sensor.shape, visitor.body, visitor.shape});
    }
    std::sort(stepSensorEnds.begin(), stepSensorEnds.end(),
              [](const SensorEndEvent& lhs, const SensorEndEvent& rhs) {
                return std::tie(lhs.sensorBody, lhs.sensorShape, lhs.visitorBody,
                                lhs.visitorShape) <
                       std::tie(rhs.sensorBody, rhs.sensorShape, rhs.visitorBody, rhs.visitorShape);
              });
    sensorEndEvents.insert(sensorEndEvents.end(), stepSensorEnds.begin(), stepSensorEnds.end());

    pruneDeadShapeLookups();
  }

  std::vector<ShapeCastHit> castProxyAll(const b2ShapeProxy& proxy, Vector2d translation,
                                         const QueryFilter& filter) const {
    if (!IsFinite(translation)) {
      return {};
    }
    struct Context {
      const Impl* impl;
      const QueryFilter* filter;
      std::vector<ShapeCastHit> hits;
    } ctx{this, &filter, {}};

    auto callback = [](b2ShapeId shapeId, b2Vec2 point, b2Vec2 normal, float fraction,
                       void* context) -> float {
      auto* c = static_cast<Context*>(context);
      const ShapeLookup lookup = c->impl->resolveShape(shapeId);
      if (!lookup.body.isValid()) {
        return -1.0f;
      }
      if (lookup.body == c->filter->ignoreBody) {
        return -1.0f;
      }
      if (lookup.isSensor && !c->filter->includeSensors) {
        return -1.0f;
      }
      const bool initialOverlap = (fraction == 0.0f && normal.x == 0.0f && normal.y == 0.0f);
      c->hits.push_back(ShapeCastHit{lookup.body, lookup.shape, lookup.chain, FromB2(point),
                                     FromB2(normal), static_cast<double>(fraction),
                                     initialOverlap});
      return 1.0f;
    };

    b2World_CastShape(worldId, &proxy, ToB2(translation), ToB2(filter), callback, &ctx);
    std::sort(ctx.hits.begin(), ctx.hits.end(),
              [](const ShapeCastHit& lhs, const ShapeCastHit& rhs) {
                return std::tie(lhs.fraction, lhs.body, lhs.shape, lhs.chain) <
                       std::tie(rhs.fraction, rhs.body, rhs.shape, rhs.chain);
              });
    return ctx.hits;
  }

  void runSingleStep(double dt) {
    const float stepDt = static_cast<float>((dt > 0.0 && IsFinite(dt)) ? dt : config.fixedTimeStep);
    b2World_Step(worldId, stepDt, config.subStepCount);
    ++stepCount;
    appendStepEvents();
  }
};

PhysicsWorld2D::PhysicsWorld2D(const PhysicsWorldConfig& config) {
  PhysicsWorldConfig safe = config;
  if (!IsFinite(safe.gravity)) {
    safe.gravity = {0.0, -9.81};
  }
  if (!IsFinite(safe.fixedTimeStep) || safe.fixedTimeStep <= 0.0) {
    safe.fixedTimeStep = 1.0 / 60.0;
  }
  safe.subStepCount = std::clamp(safe.subStepCount, 1, 64);
  if (!IsFinite(safe.hitEventThreshold) || safe.hitEventThreshold < 0.0) {
    safe.hitEventThreshold = 0.5;
  }
  if (!IsFinite(safe.restitutionThreshold) || safe.restitutionThreshold < 0.0) {
    safe.restitutionThreshold = 0.5;
  }
  impl_ = std::make_unique<Impl>(safe);
}

Expected<PhysicsWorld2D, PhysicsError> PhysicsWorld2D::Create(const PhysicsWorldConfig& config) {
  if (auto valid = ValidateWorldConfig(config); !valid.has_value()) {
    return Unexpected(valid.error());
  }
  return PhysicsWorld2D(config);
}

PhysicsWorld2D::~PhysicsWorld2D() = default;
PhysicsWorld2D::PhysicsWorld2D(PhysicsWorld2D&& other) noexcept = default;
PhysicsWorld2D& PhysicsWorld2D::operator=(PhysicsWorld2D&& other) noexcept = default;

const PhysicsWorldConfig& PhysicsWorld2D::config() const {
  return impl_->config;
}

Expected<void, PhysicsError> PhysicsWorld2D::setGravity(Vector2d gravity) {
  if (!IsFinite(gravity)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  impl_->config.gravity = gravity;
  b2World_SetGravity(impl_->worldId, ToB2(gravity));
  return {};
}

Vector2d PhysicsWorld2D::gravity() const {
  return FromB2(b2World_GetGravity(impl_->worldId));
}

Expected<void, PhysicsError> PhysicsWorld2D::setHitEventThreshold(double speedThreshold) {
  if (!IsFinite(speedThreshold) || speedThreshold < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  impl_->config.hitEventThreshold = speedThreshold;
  b2World_SetHitEventThreshold(impl_->worldId, static_cast<float>(speedThreshold));
  return {};
}

void PhysicsWorld2D::step(double timeStep) {
  impl_->clearEvents();
  impl_->runSingleStep(timeStep);
}

int32_t PhysicsWorld2D::advance(double frameDeltaSeconds, int32_t maxSubSteps) {
  impl_->clearEvents();
  if (!IsFinite(frameDeltaSeconds) || frameDeltaSeconds <= 0.0 || maxSubSteps <= 0) {
    return 0;
  }
  const double fixedDt = impl_->config.fixedTimeStep;
  impl_->accumulator += frameDeltaSeconds;
  const double maxAccum = fixedDt * static_cast<double>(maxSubSteps);
  if (impl_->accumulator > maxAccum + fixedDt) {
    impl_->accumulator = maxAccum;
  }
  int32_t executed = 0;
  while (impl_->accumulator + 1e-12 >= fixedDt && executed < maxSubSteps) {
    impl_->accumulator = std::max(0.0, impl_->accumulator - fixedDt);
    impl_->runSingleStep(fixedDt);
    ++executed;
  }
  return executed;
}

uint64_t PhysicsWorld2D::stepCount() const {
  return impl_->stepCount;
}

double PhysicsWorld2D::accumulator() const {
  return impl_->accumulator;
}

Expected<BodyId, PhysicsError> PhysicsWorld2D::createBody(const BodyDesc& desc) {
  const BodyId id{impl_->nextBodyId};
  Expected<BodyId, PhysicsError> created = impl_->createBodyWithId(id, desc, true);
  if (created.has_value()) {
    ++impl_->nextBodyId;
  }
  return created;
}

bool PhysicsWorld2D::destroyBody(BodyId id) {
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return false;
  }
  for (ShapeId sid : it->second.shapes) {
    if (auto sit = impl_->shapes.find(sid); sit != impl_->shapes.end()) {
      const uint64_t key = b2StoreShapeId(sit->second.b2Id);
      if (auto lit = impl_->shapeLookup.find(key); lit != impl_->shapeLookup.end()) {
        lit->second.alive = false;
      }
      impl_->shapes.erase(sit);
    }
  }
  for (ChainId cid : it->second.chains) {
    if (auto cit = impl_->chains.find(cid); cit != impl_->chains.end()) {
      for (uint64_t key : cit->second.segmentShapeKeys) {
        if (auto lit = impl_->shapeLookup.find(key); lit != impl_->shapeLookup.end()) {
          lit->second.alive = false;
        }
      }
      impl_->chains.erase(cit);
    }
  }
  b2DestroyBody(it->second.b2Id);
  impl_->bodies.erase(it);
  return true;
}

bool PhysicsWorld2D::isBodyValid(BodyId id) const {
  return impl_->bodies.contains(id);
}

std::vector<BodyId> PhysicsWorld2D::bodies() const {
  std::vector<BodyId> result;
  result.reserve(impl_->bodies.size());
  for (const auto& [id, _] : impl_->bodies) {
    result.push_back(id);
  }
  return result;
}

std::size_t PhysicsWorld2D::bodyCount() const {
  return impl_->bodies.size();
}

std::optional<BodyState> PhysicsWorld2D::bodyState(BodyId id) const {
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return std::nullopt;
  }
  const b2BodyId bid = it->second.b2Id;
  BodyState state;
  state.id = id;
  state.type = it->second.desc.type;
  state.position = FromB2(b2Body_GetPosition(bid));
  state.angle = static_cast<double>(b2Rot_GetAngle(b2Body_GetRotation(bid)));
  state.linearVelocity = FromB2(b2Body_GetLinearVelocity(bid));
  state.angularVelocity = static_cast<double>(b2Body_GetAngularVelocity(bid));
  state.mass = static_cast<double>(b2Body_GetMass(bid));
  state.inertia = static_cast<double>(b2Body_GetRotationalInertia(bid));
  state.fixedRotation = b2Body_IsFixedRotation(bid);
  state.isBullet = b2Body_IsBullet(bid);
  state.awake = b2Body_IsAwake(bid);
  state.enabled = b2Body_IsEnabled(bid);
  state.userTag = it->second.desc.userTag;
  return state;
}

Expected<void, PhysicsError> PhysicsWorld2D::setBodyTransform(BodyId id, Vector2d position,
                                                              double angle) {
  if (!IsFinite(position) || !IsFinite(angle)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_SetTransform(it->second.b2Id, ToB2(position), b2MakeRot(static_cast<float>(angle)));
  it->second.desc.position = position;
  it->second.desc.angle = angle;
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setLinearVelocity(BodyId id, Vector2d velocity) {
  if (!IsFinite(velocity)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_SetLinearVelocity(it->second.b2Id, ToB2(velocity));
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setAngularVelocity(BodyId id, double angularVelocity) {
  if (!IsFinite(angularVelocity)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_SetAngularVelocity(it->second.b2Id, static_cast<float>(angularVelocity));
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setBodyBullet(BodyId id, bool isBullet) {
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_SetBullet(it->second.b2Id, isBullet);
  it->second.desc.isBullet = isBullet;
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setBodyEnabled(BodyId id, bool enabled) {
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  if (enabled) {
    b2Body_Enable(it->second.b2Id);
  } else {
    b2Body_Disable(it->second.b2Id);
  }
  it->second.desc.enabled = enabled;
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setBodyMass(BodyId id, double mass,
                                                         std::optional<double> inertia) {
  if (!IsFinite(mass) || mass <= 0.0 ||
      (inertia.has_value() && (!IsFinite(*inertia) || *inertia < 0.0))) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  if (it->second.desc.type != BodyType::Dynamic) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  it->second.desc.massOverride = mass;
  it->second.desc.inertiaOverride = inertia;
  impl_->applyMassOverrideIfNeeded(it->second);
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::applyForce(BodyId id, Vector2d force,
                                                        Vector2d worldPoint, bool wake) {
  if (!IsFinite(force) || !IsFinite(worldPoint)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_ApplyForce(it->second.b2Id, ToB2(force), ToB2(worldPoint), wake);
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::applyForceToCenter(BodyId id, Vector2d force,
                                                                bool wake) {
  if (!IsFinite(force)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_ApplyForceToCenter(it->second.b2Id, ToB2(force), wake);
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::applyImpulse(BodyId id, Vector2d impulse,
                                                          Vector2d worldPoint, bool wake) {
  if (!IsFinite(impulse) || !IsFinite(worldPoint)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_ApplyLinearImpulse(it->second.b2Id, ToB2(impulse), ToB2(worldPoint), wake);
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::applyImpulseToCenter(BodyId id, Vector2d impulse,
                                                                  bool wake) {
  if (!IsFinite(impulse)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_ApplyLinearImpulseToCenter(it->second.b2Id, ToB2(impulse), wake);
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::applyAngularImpulse(BodyId id, double impulse,
                                                                 bool wake) {
  if (!IsFinite(impulse)) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->bodies.find(id);
  if (it == impl_->bodies.end()) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  b2Body_ApplyAngularImpulse(it->second.b2Id, static_cast<float>(impulse), wake);
  return {};
}

Expected<ShapeId, PhysicsError> PhysicsWorld2D::addCircle(BodyId bodyId, const CircleShape& circle,
                                                          const ShapeDesc& desc) {
  const ShapeId id{impl_->nextShapeId};
  Expected<ShapeId, PhysicsError> res = impl_->addShapeWithId(id, bodyId, ShapeKind::Circle, desc,
                                                              &circle, nullptr, nullptr, nullptr);
  if (res.has_value()) {
    ++impl_->nextShapeId;
  }
  return res;
}

Expected<ShapeId, PhysicsError> PhysicsWorld2D::addBox(BodyId bodyId, const BoxShape& box,
                                                       const ShapeDesc& desc) {
  const ShapeId id{impl_->nextShapeId};
  Expected<ShapeId, PhysicsError> res =
      impl_->addShapeWithId(id, bodyId, ShapeKind::Box, desc, nullptr, &box, nullptr, nullptr);
  if (res.has_value()) {
    ++impl_->nextShapeId;
  }
  return res;
}

Expected<ShapeId, PhysicsError> PhysicsWorld2D::addCapsule(BodyId bodyId,
                                                           const CapsuleShape& capsule,
                                                           const ShapeDesc& desc) {
  const ShapeId id{impl_->nextShapeId};
  Expected<ShapeId, PhysicsError> res = impl_->addShapeWithId(id, bodyId, ShapeKind::Capsule, desc,
                                                              nullptr, nullptr, &capsule, nullptr);
  if (res.has_value()) {
    ++impl_->nextShapeId;
  }
  return res;
}

Expected<ShapeId, PhysicsError> PhysicsWorld2D::addPolygon(BodyId bodyId,
                                                           const PolygonShape& polygon,
                                                           const ShapeDesc& desc) {
  const ShapeId id{impl_->nextShapeId};
  Expected<ShapeId, PhysicsError> res = impl_->addShapeWithId(id, bodyId, ShapeKind::Polygon, desc,
                                                              nullptr, nullptr, nullptr, &polygon);
  if (res.has_value()) {
    ++impl_->nextShapeId;
  }
  return res;
}

Expected<ChainId, PhysicsError> PhysicsWorld2D::addChain(BodyId bodyId, const ChainDesc& chain) {
  const ChainId id{impl_->nextChainId};
  Expected<ChainId, PhysicsError> res = impl_->addChainWithId(id, bodyId, chain);
  if (res.has_value()) {
    ++impl_->nextChainId;
  }
  return res;
}

Expected<std::vector<ChainId>, PhysicsError> PhysicsWorld2D::addChainsFromPath(
    BodyId bodyId, const Path& path, double flattenTolerance, const ChainFromPathOptions& options) {
  if (!impl_->bodies.contains(bodyId)) {
    return Unexpected(PhysicsError::InvalidBody);
  }
  if (!IsFinite(flattenTolerance) || flattenTolerance <= 0.0 ||
      !ValidateMaterial(options.material).has_value()) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  if (path.empty()) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }
  if (path.verbCount() > PhysicsLimits::kMaxChainPoints * 4) {
    return Unexpected(PhysicsError::LimitExceeded);
  }

  const Path flattened = path.flatten(flattenTolerance);
  if (flattened.empty()) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }

  struct Subpath {
    std::vector<Vector2d> points;
    bool isLoop = false;
  };
  std::vector<Subpath> subpaths;
  Subpath current;
  bool hasCurrent = false;

  auto flushCurrent = [&]() -> Expected<void, PhysicsError> {
    if (!hasCurrent) {
      return {};
    }
    if (subpaths.size() >= PhysicsLimits::kMaxChainsPerPath) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    if (current.points.size() > PhysicsLimits::kMaxChainPoints) {
      return Unexpected(PhysicsError::LimitExceeded);
    }
    if (current.points.size() >= 2) {
      if (options.forceLoop) {
        current.isLoop = true;
      }
      subpaths.push_back(std::move(current));
    }
    current = Subpath{};
    hasCurrent = false;
    return {};
  };

  PhysicsError parseError = PhysicsError::InvalidGeometry;
  bool failed = false;
  flattened.forEach([&](Path::Verb verb, std::span<const Vector2d> pts) {
    if (failed) {
      return;
    }
    switch (verb) {
      case Path::Verb::MoveTo: {
        if (auto flushed = flushCurrent(); !flushed.has_value()) {
          parseError = flushed.error();
          failed = true;
          return;
        }
        hasCurrent = true;
        current.points.push_back(pts[0]);
        break;
      }
      case Path::Verb::LineTo: {
        if (!hasCurrent) {
          hasCurrent = true;
        }
        if (current.points.size() >= PhysicsLimits::kMaxChainPoints) {
          parseError = PhysicsError::LimitExceeded;
          failed = true;
          return;
        }
        current.points.push_back(pts[0]);
        break;
      }
      case Path::Verb::ClosePath: {
        if (hasCurrent) {
          current.isLoop = true;
          if (auto flushed = flushCurrent(); !flushed.has_value()) {
            parseError = flushed.error();
            failed = true;
            return;
          }
        }
        break;
      }
      case Path::Verb::QuadTo:
      case Path::Verb::CurveTo: break;
    }
  });
  if (failed) {
    return Unexpected(parseError);
  }
  if (auto flushed = flushCurrent(); !flushed.has_value()) {
    return Unexpected(flushed.error());
  }
  if (subpaths.empty()) {
    return Unexpected(PhysicsError::InvalidGeometry);
  }

  std::vector<ChainId> created;
  created.reserve(subpaths.size());
  for (const Subpath& sp : subpaths) {
    ChainDesc desc;
    desc.points = sp.points;
    desc.isLoop = sp.isLoop;
    desc.twoSided = options.twoSided;
    desc.material = options.material;
    desc.filter = options.filter;
    desc.enableSensorEvents = options.enableSensorEvents;
    desc.userTag = options.userTag;
    Expected<ChainId, PhysicsError> id = addChain(bodyId, desc);
    if (!id.has_value()) {
      for (ChainId rollbackId : created) {
        destroyChain(rollbackId);
      }
      return Unexpected(id.error());
    }
    created.push_back(id.value());
  }
  return created;
}

bool PhysicsWorld2D::destroyShape(ShapeId id) {
  auto it = impl_->shapes.find(id);
  if (it == impl_->shapes.end()) {
    return false;
  }
  const BodyId bodyId = it->second.body;
  const uint64_t key = b2StoreShapeId(it->second.b2Id);
  if (auto lit = impl_->shapeLookup.find(key); lit != impl_->shapeLookup.end()) {
    lit->second.alive = false;
  }
  b2DestroyShape(it->second.b2Id, true);
  impl_->shapes.erase(it);
  if (auto bit = impl_->bodies.find(bodyId); bit != impl_->bodies.end()) {
    auto& vec = bit->second.shapes;
    vec.erase(std::remove(vec.begin(), vec.end(), id), vec.end());
    impl_->applyMassOverrideIfNeeded(bit->second);
  }
  return true;
}

bool PhysicsWorld2D::destroyChain(ChainId id) {
  auto it = impl_->chains.find(id);
  if (it == impl_->chains.end()) {
    return false;
  }
  const BodyId bodyId = it->second.body;
  for (uint64_t key : it->second.segmentShapeKeys) {
    if (auto lit = impl_->shapeLookup.find(key); lit != impl_->shapeLookup.end()) {
      lit->second.alive = false;
    }
  }
  for (b2ChainId cid : it->second.b2ChainIds) {
    b2DestroyChain(cid);
  }
  impl_->chains.erase(it);
  if (auto bit = impl_->bodies.find(bodyId); bit != impl_->bodies.end()) {
    auto& vec = bit->second.chains;
    vec.erase(std::remove(vec.begin(), vec.end(), id), vec.end());
  }
  return true;
}

bool PhysicsWorld2D::isShapeValid(ShapeId id) const {
  return impl_->shapes.contains(id);
}

bool PhysicsWorld2D::isChainValid(ChainId id) const {
  return impl_->chains.contains(id);
}

Expected<void, PhysicsError> PhysicsWorld2D::setShapeFilter(ShapeId id,
                                                            const CollisionFilter& filter) {
  auto it = impl_->shapes.find(id);
  if (it == impl_->shapes.end()) {
    return Unexpected(PhysicsError::InvalidShape);
  }
  b2Shape_SetFilter(it->second.b2Id, ToB2(filter));
  it->second.desc.filter = filter;
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setShapeFriction(ShapeId id, double friction) {
  if (!IsFinite(friction) || friction < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->shapes.find(id);
  if (it == impl_->shapes.end()) {
    return Unexpected(PhysicsError::InvalidShape);
  }
  b2Shape_SetFriction(it->second.b2Id, static_cast<float>(friction));
  it->second.desc.material.friction = friction;
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setShapeRestitution(ShapeId id, double restitution) {
  if (!IsFinite(restitution) || restitution < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->shapes.find(id);
  if (it == impl_->shapes.end()) {
    return Unexpected(PhysicsError::InvalidShape);
  }
  b2Shape_SetRestitution(it->second.b2Id, static_cast<float>(restitution));
  it->second.desc.material.restitution = restitution;
  return {};
}

Expected<void, PhysicsError> PhysicsWorld2D::setShapeDensity(ShapeId id, double density,
                                                             bool updateBodyMass) {
  if (!IsFinite(density) || density < 0.0) {
    return Unexpected(PhysicsError::InvalidArgument);
  }
  auto it = impl_->shapes.find(id);
  if (it == impl_->shapes.end()) {
    return Unexpected(PhysicsError::InvalidShape);
  }
  b2Shape_SetDensity(it->second.b2Id, static_cast<float>(density), updateBodyMass);
  it->second.desc.material.density = density;
  if (updateBodyMass) {
    if (auto bit = impl_->bodies.find(it->second.body); bit != impl_->bodies.end()) {
      impl_->applyMassOverrideIfNeeded(bit->second);
    }
  }
  return {};
}

std::span<const ContactBeginEvent> PhysicsWorld2D::contactBeginEvents() const {
  return impl_->contactBeginEvents;
}

std::span<const ContactEndEvent> PhysicsWorld2D::contactEndEvents() const {
  return impl_->contactEndEvents;
}

std::span<const ContactHitEvent> PhysicsWorld2D::contactHitEvents() const {
  return impl_->contactHitEvents;
}

std::span<const SensorBeginEvent> PhysicsWorld2D::sensorBeginEvents() const {
  return impl_->sensorBeginEvents;
}

std::span<const SensorEndEvent> PhysicsWorld2D::sensorEndEvents() const {
  return impl_->sensorEndEvents;
}

std::vector<RayCastHit> PhysicsWorld2D::rayCastAll(Vector2d origin, Vector2d translation,
                                                   const QueryFilter& filter) const {
  if (!IsFinite(origin) || !IsFinite(translation) || translation.lengthSquared() <= 0.0) {
    return {};
  }
  struct Context {
    const Impl* impl;
    const QueryFilter* filter;
    std::vector<RayCastHit> hits;
  } ctx{impl_.get(), &filter, {}};

  auto callback = [](b2ShapeId shapeId, b2Vec2 point, b2Vec2 normal, float fraction,
                     void* context) -> float {
    auto* c = static_cast<Context*>(context);
    const ShapeLookup lookup = c->impl->resolveShape(shapeId);
    if (!lookup.body.isValid()) {
      return -1.0f;
    }
    if (lookup.body == c->filter->ignoreBody) {
      return -1.0f;
    }
    if (lookup.isSensor && !c->filter->includeSensors) {
      return -1.0f;
    }
    c->hits.push_back(RayCastHit{lookup.body, lookup.shape, lookup.chain, FromB2(point),
                                 FromB2(normal), static_cast<double>(fraction)});
    return 1.0f;
  };

  b2World_CastRay(impl_->worldId, ToB2(origin), ToB2(translation), ToB2(filter), callback, &ctx);
  std::sort(ctx.hits.begin(), ctx.hits.end(), [](const RayCastHit& lhs, const RayCastHit& rhs) {
    return std::tie(lhs.fraction, lhs.body, lhs.shape, lhs.chain) <
           std::tie(rhs.fraction, rhs.body, rhs.shape, rhs.chain);
  });
  return ctx.hits;
}

std::optional<RayCastHit> PhysicsWorld2D::rayCastClosest(Vector2d origin, Vector2d translation,
                                                         const QueryFilter& filter) const {
  std::vector<RayCastHit> hits = rayCastAll(origin, translation, filter);
  if (hits.empty()) {
    return std::nullopt;
  }
  return hits.front();
}

std::optional<ShapeCastHit> PhysicsWorld2D::castCircleClosest(const CircleShape& worldCircle,
                                                              Vector2d translation,
                                                              const QueryFilter& filter) const {
  if (!ValidateCircle(worldCircle).has_value()) {
    return std::nullopt;
  }
  const b2Vec2 pt = ToB2(worldCircle.center);
  const b2ShapeProxy proxy = b2MakeProxy(&pt, 1, static_cast<float>(worldCircle.radius));
  std::vector<ShapeCastHit> hits = impl_->castProxyAll(proxy, translation, filter);
  if (hits.empty()) {
    return std::nullopt;
  }
  return hits.front();
}

std::vector<ShapeCastHit> PhysicsWorld2D::castCapsuleAll(const CapsuleShape& worldCapsule,
                                                         Vector2d translation,
                                                         const QueryFilter& filter) const {
  if (!ValidateCapsule(worldCapsule).has_value()) {
    return {};
  }
  const std::array<b2Vec2, 2> pts = {ToB2(worldCapsule.center1), ToB2(worldCapsule.center2)};
  const b2ShapeProxy proxy = b2MakeProxy(pts.data(), static_cast<int>(pts.size()),
                                         static_cast<float>(worldCapsule.radius));
  return impl_->castProxyAll(proxy, translation, filter);
}

std::optional<ShapeCastHit> PhysicsWorld2D::castCapsuleClosest(const CapsuleShape& worldCapsule,
                                                               Vector2d translation,
                                                               const QueryFilter& filter) const {
  std::vector<ShapeCastHit> hits = castCapsuleAll(worldCapsule, translation, filter);
  if (hits.empty()) {
    return std::nullopt;
  }
  return hits.front();
}

std::optional<ShapeCastHit> PhysicsWorld2D::castBoxClosest(const BoxShape& worldBox,
                                                           Vector2d translation,
                                                           const QueryFilter& filter) const {
  if (!ValidateBox(worldBox).has_value()) {
    return std::nullopt;
  }
  const b2Polygon poly = BuildB2Box(worldBox);
  const b2ShapeProxy proxy = b2MakeProxy(poly.vertices, poly.count, poly.radius);
  std::vector<ShapeCastHit> hits = impl_->castProxyAll(proxy, translation, filter);
  if (hits.empty()) {
    return std::nullopt;
  }
  return hits.front();
}

std::vector<BodyId> PhysicsWorld2D::overlapCapsuleBodies(const CapsuleShape& worldCapsule,
                                                         const QueryFilter& filter) const {
  if (!ValidateCapsule(worldCapsule).has_value()) {
    return {};
  }
  const std::array<b2Vec2, 2> pts = {ToB2(worldCapsule.center1), ToB2(worldCapsule.center2)};
  const b2ShapeProxy proxy = b2MakeProxy(pts.data(), static_cast<int>(pts.size()),
                                         static_cast<float>(worldCapsule.radius));

  struct Context {
    const Impl* impl;
    const QueryFilter* filter;
    std::vector<BodyId> bodies;
  } ctx{impl_.get(), &filter, {}};

  auto callback = [](b2ShapeId shapeId, void* context) -> bool {
    auto* c = static_cast<Context*>(context);
    const ShapeLookup lookup = c->impl->resolveShape(shapeId);
    if (!lookup.body.isValid() || lookup.body == c->filter->ignoreBody) {
      return true;
    }
    if (lookup.isSensor && !c->filter->includeSensors) {
      return true;
    }
    c->bodies.push_back(lookup.body);
    return true;
  };

  b2World_OverlapShape(impl_->worldId, &proxy, ToB2(filter), callback, &ctx);
  std::sort(ctx.bodies.begin(), ctx.bodies.end());
  ctx.bodies.erase(std::unique(ctx.bodies.begin(), ctx.bodies.end()), ctx.bodies.end());
  return ctx.bodies;
}

std::vector<ShapeId> PhysicsWorld2D::overlapAABB(const Box2d& aabb,
                                                 const QueryFilter& filter) const {
  if (!IsFinite(aabb.topLeft) || !IsFinite(aabb.bottomRight)) {
    return {};
  }
  const b2AABB box{
      {static_cast<float>(std::min(aabb.topLeft.x, aabb.bottomRight.x)),
       static_cast<float>(std::min(aabb.topLeft.y, aabb.bottomRight.y))},
      {static_cast<float>(std::max(aabb.topLeft.x, aabb.bottomRight.x)),
       static_cast<float>(std::max(aabb.topLeft.y, aabb.bottomRight.y))},
  };

  struct Context {
    const Impl* impl;
    const QueryFilter* filter;
    std::vector<ShapeId> shapes;
  } ctx{impl_.get(), &filter, {}};

  auto callback = [](b2ShapeId shapeId, void* context) -> bool {
    auto* c = static_cast<Context*>(context);
    const ShapeLookup lookup = c->impl->resolveShape(shapeId);
    if (!lookup.body.isValid() || !lookup.shape.isValid() || lookup.body == c->filter->ignoreBody) {
      return true;
    }
    if (lookup.isSensor && !c->filter->includeSensors) {
      return true;
    }
    c->shapes.push_back(lookup.shape);
    return true;
  };

  b2World_OverlapAABB(impl_->worldId, box, ToB2(filter), callback, &ctx);
  std::sort(ctx.shapes.begin(), ctx.shapes.end());
  ctx.shapes.erase(std::unique(ctx.shapes.begin(), ctx.shapes.end()), ctx.shapes.end());
  return ctx.shapes;
}

uint64_t PhysicsWorld2D::stateHash() const {
  uint64_t hash = kFnvOffsetBasis;
  HashUint64(hash, impl_->stepCount);
  HashFloat(hash, static_cast<float>(impl_->config.gravity.x));
  HashFloat(hash, static_cast<float>(impl_->config.gravity.y));
  HashFloat(hash, static_cast<float>(impl_->config.fixedTimeStep));
  HashUint32(hash, static_cast<uint32_t>(impl_->config.subStepCount));
  HashUint32(hash, impl_->nextBodyId);
  HashUint32(hash, impl_->nextShapeId);
  HashUint32(hash, impl_->nextChainId);

  for (const auto& [id, entry] : impl_->bodies) {
    const b2BodyId bid = entry.b2Id;
    const b2Vec2 pos = b2Body_GetPosition(bid);
    const b2Rot rot = b2Body_GetRotation(bid);
    const b2Vec2 vel = b2Body_GetLinearVelocity(bid);
    const float angVel = b2Body_GetAngularVelocity(bid);
    const float mass = b2Body_GetMass(bid);

    HashUint32(hash, id.value);
    HashUint8(hash, static_cast<uint8_t>(entry.desc.type));
    HashUint8(hash, b2Body_IsEnabled(bid) ? 1U : 0U);
    HashUint8(hash, b2Body_IsAwake(bid) ? 1U : 0U);
    HashUint8(hash, b2Body_IsFixedRotation(bid) ? 1U : 0U);
    HashUint8(hash, b2Body_IsBullet(bid) ? 1U : 0U);
    HashUint64(hash, entry.desc.userTag);
    HashFloat(hash, pos.x);
    HashFloat(hash, pos.y);
    HashFloat(hash, b2Rot_GetAngle(rot));
    HashFloat(hash, vel.x);
    HashFloat(hash, vel.y);
    HashFloat(hash, angVel);
    HashFloat(hash, mass);
  }
  return hash;
}

PhysicsSnapshot PhysicsWorld2D::snapshot() const {
  PhysicsSnapshot snap;
  snap.config = impl_->config;
  snap.stepCount = impl_->stepCount;
  snap.accumulator = impl_->accumulator;
  snap.nextBodyId = impl_->nextBodyId;
  snap.nextShapeId = impl_->nextShapeId;
  snap.nextChainId = impl_->nextChainId;

  snap.bodies.reserve(impl_->bodies.size());
  for (const auto& [id, entry] : impl_->bodies) {
    const b2BodyId bid = entry.b2Id;
    PhysicsSnapshot::BodyRecord rec;
    rec.id = id;
    rec.desc = entry.desc;
    const b2Rot rot = b2Body_GetRotation(bid);
    rec.desc.position = FromB2(b2Body_GetPosition(bid));
    rec.desc.angle = static_cast<double>(b2Rot_GetAngle(rot));
    rec.rotCos = static_cast<double>(rot.c);
    rec.rotSin = static_cast<double>(rot.s);
    rec.hasExactRotation = true;
    rec.desc.linearVelocity = FromB2(b2Body_GetLinearVelocity(bid));
    rec.desc.angularVelocity = static_cast<double>(b2Body_GetAngularVelocity(bid));
    rec.desc.fixedRotation = b2Body_IsFixedRotation(bid);
    rec.desc.isBullet = b2Body_IsBullet(bid);
    rec.desc.enabled = b2Body_IsEnabled(bid);
    rec.awake = b2Body_IsAwake(bid);
    snap.bodies.push_back(std::move(rec));
  }

  snap.shapes.reserve(impl_->shapes.size());
  for (const auto& [id, entry] : impl_->shapes) {
    PhysicsSnapshot::ShapeRecord rec;
    rec.id = id;
    rec.body = entry.body;
    rec.kind = entry.kind;
    rec.desc = entry.desc;
    rec.circle = entry.circle;
    rec.box = entry.box;
    rec.capsule = entry.capsule;
    rec.polygon = entry.polygon;
    snap.shapes.push_back(std::move(rec));
  }

  snap.chains.reserve(impl_->chains.size());
  for (const auto& [id, entry] : impl_->chains) {
    PhysicsSnapshot::ChainRecord rec;
    rec.id = id;
    rec.body = entry.body;
    rec.desc = entry.desc;
    snap.chains.push_back(std::move(rec));
  }
  return snap;
}

Expected<void, PhysicsError> PhysicsWorld2D::restore(const PhysicsSnapshot& snap) {
  if (!ValidateWorldConfig(snap.config).has_value() || !IsFinite(snap.accumulator) ||
      snap.accumulator < 0.0 || snap.nextBodyId == 0 || snap.nextShapeId == 0 ||
      snap.nextChainId == 0) {
    return Unexpected(PhysicsError::InvalidSnapshot);
  }
  if (snap.bodies.size() > PhysicsLimits::kMaxBodies ||
      snap.shapes.size() > PhysicsLimits::kMaxTotalShapes ||
      snap.chains.size() > PhysicsLimits::kMaxTotalShapes) {
    return Unexpected(PhysicsError::LimitExceeded);
  }

  auto rebuilt = std::make_unique<Impl>(snap.config);
  rebuilt->stepCount = snap.stepCount;
  rebuilt->accumulator = snap.accumulator;
  rebuilt->nextBodyId = snap.nextBodyId;
  rebuilt->nextShapeId = snap.nextShapeId;
  rebuilt->nextChainId = snap.nextChainId;

  for (const PhysicsSnapshot::BodyRecord& rec : snap.bodies) {
    if (!rec.id.isValid() || rec.id.value >= snap.nextBodyId) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    std::optional<b2Rot> exactRot;
    if (rec.hasExactRotation) {
      const double normSq = rec.rotCos * rec.rotCos + rec.rotSin * rec.rotSin;
      if (!IsFinite(rec.rotCos) || !IsFinite(rec.rotSin) || normSq < 0.99 || normSq > 1.01) {
        return Unexpected(PhysicsError::InvalidSnapshot);
      }
      exactRot = b2Rot{static_cast<float>(rec.rotCos), static_cast<float>(rec.rotSin)};
    }
    if (auto res = rebuilt->createBodyWithId(rec.id, rec.desc, rec.awake, exactRot);
        !res.has_value()) {
      return Unexpected(res.error());
    }
  }

  for (const PhysicsSnapshot::ShapeRecord& rec : snap.shapes) {
    if (!rec.id.isValid() || rec.id.value >= snap.nextShapeId) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    const CircleShape* circle = (rec.kind == ShapeKind::Circle) ? &rec.circle : nullptr;
    const BoxShape* box = (rec.kind == ShapeKind::Box) ? &rec.box : nullptr;
    const CapsuleShape* capsule = (rec.kind == ShapeKind::Capsule) ? &rec.capsule : nullptr;
    const PolygonShape* polygon = (rec.kind == ShapeKind::Polygon) ? &rec.polygon : nullptr;
    if (auto res = rebuilt->addShapeWithId(rec.id, rec.body, rec.kind, rec.desc, circle, box,
                                           capsule, polygon);
        !res.has_value()) {
      return Unexpected(res.error());
    }
  }

  for (const PhysicsSnapshot::ChainRecord& rec : snap.chains) {
    if (!rec.id.isValid() || rec.id.value >= snap.nextChainId) {
      return Unexpected(PhysicsError::InvalidSnapshot);
    }
    if (auto res = rebuilt->addChainWithId(rec.id, rec.body, rec.desc); !res.has_value()) {
      return Unexpected(res.error());
    }
  }

  // INVARIANT: Re-apply saved velocities after all shapes are attached because attaching an
  // off-center shape shifts the body's center of mass and adjusts linearVelocity by omega x dc.
  for (const PhysicsSnapshot::BodyRecord& rec : snap.bodies) {
    if (rec.desc.type != BodyType::Static) {
      if (auto it = rebuilt->bodies.find(rec.id); it != rebuilt->bodies.end()) {
        b2Body_SetLinearVelocity(it->second.b2Id, ToB2(rec.desc.linearVelocity));
        b2Body_SetAngularVelocity(it->second.b2Id, static_cast<float>(rec.desc.angularVelocity));
      }
    }
  }

  // INVARIANT: Re-apply exact awake flags in two passes (sleeping first, then awake) after shape
  // attachment because Box2D wakes bodies on shape creation and sleeping one body sleeps its
  // island.
  for (const PhysicsSnapshot::BodyRecord& rec : snap.bodies) {
    if (rec.desc.type == BodyType::Dynamic && !rec.awake) {
      if (auto it = rebuilt->bodies.find(rec.id); it != rebuilt->bodies.end()) {
        b2Body_SetAwake(it->second.b2Id, false);
      }
    }
  }
  for (const PhysicsSnapshot::BodyRecord& rec : snap.bodies) {
    if (rec.desc.type == BodyType::Dynamic && rec.awake) {
      if (auto it = rebuilt->bodies.find(rec.id); it != rebuilt->bodies.end()) {
        b2Body_SetAwake(it->second.b2Id, true);
      }
    }
  }

  impl_ = std::move(rebuilt);
  return {};
}

std::vector<DebugShapeRecord> PhysicsWorld2D::collectDebugShapes() const {
  std::vector<DebugShapeRecord> records;
  records.reserve(impl_->shapes.size() + impl_->chains.size());

  auto makeBase = [&](const BodyEntry& body) -> DebugShapeRecord {
    DebugShapeRecord rec;
    rec.body = body.id;
    rec.bodyType = body.desc.type;
    rec.awake = b2Body_IsAwake(body.b2Id);
    rec.enabled = b2Body_IsEnabled(body.b2Id);
    rec.bodyPosition = FromB2(b2Body_GetPosition(body.b2Id));
    rec.linearVelocity = FromB2(b2Body_GetLinearVelocity(body.b2Id));
    rec.bodyAngle = static_cast<double>(b2Rot_GetAngle(b2Body_GetRotation(body.b2Id)));
    return rec;
  };

  for (const auto& [shapeId, shape] : impl_->shapes) {
    const auto bit = impl_->bodies.find(shape.body);
    if (bit == impl_->bodies.end()) {
      continue;
    }
    const b2Transform xf = b2Body_GetTransform(bit->second.b2Id);
    DebugShapeRecord rec = makeBase(bit->second);
    rec.kind = shape.kind;
    rec.isSensor = shape.desc.isSensor;

    switch (shape.kind) {
      case ShapeKind::Circle: {
        const b2Circle c = b2Shape_GetCircle(shape.b2Id);
        rec.center1 = FromB2(b2TransformPoint(xf, c.center));
        rec.radius = static_cast<double>(c.radius);
        break;
      }
      case ShapeKind::Box:
      case ShapeKind::Polygon: {
        const b2Polygon poly = b2Shape_GetPolygon(shape.b2Id);
        rec.radius = static_cast<double>(poly.radius);
        rec.points.reserve(static_cast<std::size_t>(poly.count));
        for (int i = 0; i < poly.count; ++i) {
          rec.points.push_back(FromB2(b2TransformPoint(xf, poly.vertices[i])));
        }
        break;
      }
      case ShapeKind::Capsule: {
        const b2Capsule cap = b2Shape_GetCapsule(shape.b2Id);
        rec.center1 = FromB2(b2TransformPoint(xf, cap.center1));
        rec.center2 = FromB2(b2TransformPoint(xf, cap.center2));
        rec.radius = static_cast<double>(cap.radius);
        break;
      }
      case ShapeKind::Chain: break;
    }
    records.push_back(std::move(rec));
  }

  for (const auto& [chainId, chain] : impl_->chains) {
    const auto bit = impl_->bodies.find(chain.body);
    if (bit == impl_->bodies.end()) {
      continue;
    }
    const b2Transform xf = b2Body_GetTransform(bit->second.b2Id);
    DebugShapeRecord rec = makeBase(bit->second);
    rec.kind = ShapeKind::Chain;
    rec.isLoop = chain.desc.isLoop;
    rec.points.reserve(chain.desc.points.size());
    for (const Vector2d& pt : chain.desc.points) {
      rec.points.push_back(FromB2(b2TransformPoint(xf, ToB2(pt))));
    }
    records.push_back(std::move(rec));
  }

  return records;
}

}  // namespace donner::engine
