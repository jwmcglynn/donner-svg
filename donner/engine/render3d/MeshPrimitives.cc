#include "donner/engine/render3d/MeshPrimitives.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

namespace donner::engine::render3d {

namespace {

constexpr float kPi = 3.14159265358979323846f;

/// Appends one flat triangle with its face normal; positions are counterclockwise from outside.
void AddTriangle(MeshData& mesh, const Vector3f& a, const Vector3f& b, const Vector3f& c,
                 const Vector4f& color, Vector2f uvA = {}, Vector2f uvB = {}, Vector2f uvC = {}) {
  Vector3f normal = (b - a).cross(c - a).normalized();
  if (normal == Vector3f{}) {
    return;
  }
  const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
  mesh.vertices.push_back({a, normal, color, uvA});
  mesh.vertices.push_back({b, normal, color, uvB});
  mesh.vertices.push_back({c, normal, color, uvC});
  mesh.indices.push_back(base);
  mesh.indices.push_back(base + 1);
  mesh.indices.push_back(base + 2);
}

/// Appends a flat quad a-b-c-d, counterclockwise from outside.
void AddQuad(MeshData& mesh, const Vector3f& a, const Vector3f& b, const Vector3f& c,
             const Vector3f& d, const Vector4f& color) {
  AddTriangle(mesh, a, b, c, color, {0, 1}, {1, 1}, {1, 0});
  AddTriangle(mesh, a, c, d, color, {0, 1}, {1, 0}, {0, 0});
}

uint32_t ClampSegments(uint32_t segments) {
  return std::clamp<uint32_t>(segments, 3, 64);
}

/// Deterministic integer hash mapped to [-1, 1].
float HashSigned(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return static_cast<float>(x & 0xFFFFFF) / static_cast<float>(0xFFFFFF) * 2.0f - 1.0f;
}

}  // namespace

MeshData MakeBox(const Vector3f& size, const Vector4f& topColor, const Vector4f& sideColor) {
  MeshData mesh;
  const float hx = size.x * 0.5f;
  const float hz = size.z * 0.5f;
  const float h = size.y;
  const Vector3f p000{-hx, 0, -hz}, p100{hx, 0, -hz}, p010{-hx, h, -hz}, p110{hx, h, -hz};
  const Vector3f p001{-hx, 0, hz}, p101{hx, 0, hz}, p011{-hx, h, hz}, p111{hx, h, hz};
  AddQuad(mesh, p011, p111, p110, p010, topColor);   // +y
  AddQuad(mesh, p000, p100, p101, p001, sideColor);  // -y
  AddQuad(mesh, p001, p101, p111, p011, sideColor);  // +z
  AddQuad(mesh, p100, p000, p010, p110, sideColor);  // -z
  AddQuad(mesh, p101, p100, p110, p111, sideColor);  // +x
  AddQuad(mesh, p000, p001, p011, p010, sideColor);  // -x
  return mesh;
}

MeshData MakeCone(float radius, float height, uint32_t segments, const Vector4f& color) {
  MeshData mesh;
  const uint32_t n = ClampSegments(segments);
  const Vector3f apex{0, height, 0};
  const Vector3f center{0, 0, 0};
  for (uint32_t i = 0; i < n; ++i) {
    const float a0 = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(n);
    const float a1 = 2.0f * kPi * static_cast<float>(i + 1) / static_cast<float>(n);
    const Vector3f p0{radius * std::cos(a0), 0, -radius * std::sin(a0)};
    const Vector3f p1{radius * std::cos(a1), 0, -radius * std::sin(a1)};
    AddTriangle(mesh, p0, p1, apex, color);
    AddTriangle(mesh, center, p1, p0, color);
  }
  return mesh;
}

MeshData MakeCylinder(float radius, float height, uint32_t segments, const Vector4f& color) {
  MeshData mesh;
  const uint32_t n = ClampSegments(segments);
  const Vector3f top{0, height, 0};
  const Vector3f bottom{0, 0, 0};
  for (uint32_t i = 0; i < n; ++i) {
    const float a0 = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(n);
    const float a1 = 2.0f * kPi * static_cast<float>(i + 1) / static_cast<float>(n);
    const Vector3f p0{radius * std::cos(a0), 0, -radius * std::sin(a0)};
    const Vector3f p1{radius * std::cos(a1), 0, -radius * std::sin(a1)};
    const Vector3f q0{p0.x, height, p0.z};
    const Vector3f q1{p1.x, height, p1.z};
    AddQuad(mesh, p0, p1, q1, q0, color);
    AddTriangle(mesh, top, q0, q1, color);
    AddTriangle(mesh, bottom, p1, p0, color);
  }
  return mesh;
}

MeshData MakeRock(float radius, uint32_t seed, const Vector4f& color) {
  const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
  std::vector<Vector3f> points = {
      {-1, t, 0},  {1, t, 0},  {-1, -t, 0}, {1, -t, 0}, {0, -1, t},  {0, 1, t},
      {0, -1, -t}, {0, 1, -t}, {t, 0, -1},  {t, 0, 1},  {-t, 0, -1}, {-t, 0, 1},
  };
  for (Vector3f& p : points) {
    p = p.normalized();
  }
  std::vector<std::array<uint32_t, 3>> faces = {
      {0, 11, 5},  {0, 5, 1},  {0, 1, 7},  {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4},
      {11, 10, 2}, {10, 7, 6}, {7, 1, 8},  {3, 9, 4},  {3, 4, 2},   {3, 2, 6}, {3, 6, 8},
      {3, 8, 9},   {4, 9, 5},  {2, 4, 11}, {6, 2, 10}, {8, 6, 7},   {9, 8, 1},
  };

  // One subdivision; shared midpoints keep the jittered surface watertight.
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> midpoints;
  auto midpoint = [&](uint32_t a, uint32_t b) {
    const auto key = std::make_pair(std::min(a, b), std::max(a, b));
    if (auto it = midpoints.find(key); it != midpoints.end()) {
      return it->second;
    }
    points.push_back(((points[a] + points[b]) * 0.5f).normalized());
    const uint32_t index = static_cast<uint32_t>(points.size() - 1);
    midpoints.emplace(key, index);
    return index;
  };
  std::vector<std::array<uint32_t, 3>> subdivided;
  for (const auto& f : faces) {
    const uint32_t ab = midpoint(f[0], f[1]);
    const uint32_t bc = midpoint(f[1], f[2]);
    const uint32_t ca = midpoint(f[2], f[0]);
    subdivided.push_back({f[0], ab, ca});
    subdivided.push_back({f[1], bc, ab});
    subdivided.push_back({f[2], ca, bc});
    subdivided.push_back({ab, bc, ca});
  }

  float minY = 0.0f;
  for (size_t i = 0; i < points.size(); ++i) {
    const uint32_t key = seed * 7919u + static_cast<uint32_t>(i) * 104729u;
    const float jitter = 1.0f + 0.18f * HashSigned(key);
    Vector3f p = points[i] * (radius * jitter);
    p.y *= 0.7f;
    points[i] = p;
    minY = std::min(minY, p.y);
  }
  // Sink the rock slightly below the ground so it sits without a visible gap.
  const float lift = -minY * 0.8f;
  MeshData mesh;
  for (const auto& f : subdivided) {
    const Vector3f a = points[f[0]] + Vector3f{0, lift, 0};
    const Vector3f b = points[f[1]] + Vector3f{0, lift, 0};
    const Vector3f c = points[f[2]] + Vector3f{0, lift, 0};
    const Vector3f centroid = points[f[0]] + points[f[1]] + points[f[2]];
    if ((b - a).cross(c - a).dot(centroid) >= 0.0f) {
      AddTriangle(mesh, a, b, c, color);
    } else {
      AddTriangle(mesh, a, c, b, color);
    }
  }
  return mesh;
}

MeshData MakePlane(float width, float depth, const Vector4f& color) {
  MeshData mesh;
  const float hx = width * 0.5f;
  const float hz = depth * 0.5f;
  AddQuad(mesh, {-hx, 0, hz}, {hx, 0, hz}, {hx, 0, -hz}, {-hx, 0, -hz}, color);
  return mesh;
}

}  // namespace donner::engine::render3d
