#include "donner/engine/gltf/MeshBuilder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "donner/base/MathUtils.h"

namespace donner::engine {
namespace {

constexpr float kMinExtent = 1e-4f;
constexpr float kTwoPi = 2.0f * MathConstants<float>::kPi;

Vec3f Sub(const Vec3f& a, const Vec3f& b) {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3f Add(const Vec3f& a, const Vec3f& b) {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3f Mul(const Vec3f& v, float s) {
  return {v.x * s, v.y * s, v.z * s};
}

Vec3f Cross(const Vec3f& a, const Vec3f& b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

float Length(const Vec3f& v) {
  return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

Vec3f NormalizeOrFallback(const Vec3f& v, const Vec3f& fallback = {0.0f, 1.0f, 0.0f}) {
  const float len = Length(v);
  if (len <= 1e-8f || !std::isfinite(len)) {
    return fallback;
  }
  const float inv = 1.0f / len;
  return {v.x * inv, v.y * inv, v.z * inv};
}

Vec3f ClampSize(const Vec3f& size) {
  return {std::max(size.x, kMinExtent), std::max(size.y, kMinExtent), std::max(size.z, kMinExtent)};
}

std::uint32_t HashUint32(std::uint32_t value) {
  value ^= value >> 16u;
  value *= 0x7FEB352Du;
  value ^= value >> 15u;
  value *= 0x846CA68Bu;
  value ^= value >> 16u;
  return value;
}

float HashUnitFloat(std::uint32_t seed, std::uint32_t index) {
  const std::uint32_t mixed = HashUint32(seed ^ (index * 0x9E3779B9u));
  return static_cast<float>(mixed & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

void PushVertex(GltfPrimitive& prim, const Vec3f& pos, const Vec3f& normal, const Vec2f& uv,
                const Vec4f& color) {
  prim.positions.push_back(pos);
  prim.normals.push_back(normal);
  prim.uvs.push_back(uv);
  prim.colors.push_back(color);
}

void PushQuad(GltfPrimitive& prim, const Vec3f& p0, const Vec3f& p1, const Vec3f& p2,
              const Vec3f& p3, const Vec3f& normal, const Vec4f& color) {
  const auto base = static_cast<std::uint32_t>(prim.positions.size());
  PushVertex(prim, p0, normal, {0.0f, 1.0f}, color);
  PushVertex(prim, p1, normal, {1.0f, 1.0f}, color);
  PushVertex(prim, p2, normal, {1.0f, 0.0f}, color);
  PushVertex(prim, p3, normal, {0.0f, 0.0f}, color);
  prim.indices.insert(prim.indices.end(), {base, base + 1u, base + 2u, base, base + 2u, base + 3u});
}

void PushTriangle(GltfPrimitive& prim, const Vec3f& p0, const Vec3f& p1, const Vec3f& p2,
                  const Vec3f& normal, const Vec4f& color) {
  const auto base = static_cast<std::uint32_t>(prim.positions.size());
  PushVertex(prim, p0, normal, {0.0f, 1.0f}, color);
  PushVertex(prim, p1, normal, {1.0f, 1.0f}, color);
  PushVertex(prim, p2, normal, {0.5f, 0.0f}, color);
  prim.indices.insert(prim.indices.end(), {base, base + 1u, base + 2u});
}

void AddRoundedBoxFace(GltfPrimitive& prim, const Vec3f& halfInner, float radius, int axis,
                       float sign, std::uint32_t gridN, const Vec4f& color) {
  const std::array<float, 3> halfInnerArr = {halfInner.x, halfInner.y, halfInner.z};
  const int uAxis = (axis + 1) % 3;
  const int vAxis = (axis + 2) % 3;
  const auto base = static_cast<std::uint32_t>(prim.positions.size());

  for (std::uint32_t iv = 0; iv <= gridN; ++iv) {
    const float tv = static_cast<float>(iv) / static_cast<float>(gridN);
    const float sv = (tv * 2.0f) - 1.0f;
    for (std::uint32_t iu = 0; iu <= gridN; ++iu) {
      const float tu = static_cast<float>(iu) / static_cast<float>(gridN);
      const float su = (tu * 2.0f) - 1.0f;
      std::array<float, 3> cube{};
      cube[static_cast<std::size_t>(axis)] =
          sign * (halfInnerArr[static_cast<std::size_t>(axis)] + radius);
      cube[static_cast<std::size_t>(uAxis)] =
          su * (halfInnerArr[static_cast<std::size_t>(uAxis)] + radius);
      cube[static_cast<std::size_t>(vAxis)] =
          sv * (halfInnerArr[static_cast<std::size_t>(vAxis)] + radius);

      std::array<float, 3> clamped{};
      for (int k = 0; k < 3; ++k) {
        clamped[static_cast<std::size_t>(k)] = std::clamp(
            cube[static_cast<std::size_t>(k)], -halfInnerArr[static_cast<std::size_t>(k)],
            halfInnerArr[static_cast<std::size_t>(k)]);
      }

      const Vec3f clampedVec = {clamped[0], clamped[1], clamped[2]};
      const Vec3f cubeVec = {cube[0], cube[1], cube[2]};
      std::array<float, 3> fallbackArr = {0.0f, 0.0f, 0.0f};
      fallbackArr[static_cast<std::size_t>(axis)] = sign;
      const Vec3f normal = NormalizeOrFallback(Sub(cubeVec, clampedVec),
                                               {fallbackArr[0], fallbackArr[1], fallbackArr[2]});
      const Vec3f pos = Add(clampedVec, Mul(normal, radius));
      PushVertex(prim, pos, normal, {tu, 1.0f - tv}, color);
    }
  }

  const std::uint32_t stride = gridN + 1u;
  for (std::uint32_t iv = 0; iv < gridN; ++iv) {
    for (std::uint32_t iu = 0; iu < gridN; ++iu) {
      const std::uint32_t i00 = base + iv * stride + iu;
      const std::uint32_t i10 = i00 + 1u;
      const std::uint32_t i01 = i00 + stride;
      const std::uint32_t i11 = i01 + 1u;
      if (sign > 0.0f) {
        prim.indices.insert(prim.indices.end(), {i00, i10, i11, i00, i11, i01});
      } else {
        prim.indices.insert(prim.indices.end(), {i00, i11, i10, i00, i01, i11});
      }
    }
  }
}

void AddDiskCap(GltfPrimitive& prim, float y, float radius, float normalY, std::uint32_t segments,
                const Vec4f& color) {
  if (radius <= 0.0f) {
    return;
  }
  const Vec3f normal = {0.0f, normalY, 0.0f};
  const auto centerIndex = static_cast<std::uint32_t>(prim.positions.size());
  PushVertex(prim, {0.0f, y, 0.0f}, normal, {0.5f, 0.5f}, color);

  const auto ringStart = static_cast<std::uint32_t>(prim.positions.size());
  for (std::uint32_t i = 0; i <= segments; ++i) {
    const float angle = kTwoPi * (static_cast<float>(i) / static_cast<float>(segments));
    const float cx = std::cos(angle);
    const float sz = std::sin(angle);
    PushVertex(prim, {cx * radius, y, sz * radius}, normal, {0.5f + 0.5f * cx, 0.5f + 0.5f * sz},
               color);
  }

  for (std::uint32_t i = 0; i < segments; ++i) {
    if (normalY > 0.0f) {
      prim.indices.insert(prim.indices.end(), {centerIndex, ringStart + i + 1u, ringStart + i});
    } else {
      prim.indices.insert(prim.indices.end(), {centerIndex, ringStart + i, ringStart + i + 1u});
    }
  }
}

void BuildIcosahedron(std::vector<Vec3f>& verts, std::vector<std::uint32_t>& indices) {
  const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
  const std::array<Vec3f, 12> raw = {{
      {-1.0f, t, 0.0f},
      {1.0f, t, 0.0f},
      {-1.0f, -t, 0.0f},
      {1.0f, -t, 0.0f},
      {0.0f, -1.0f, t},
      {0.0f, 1.0f, t},
      {0.0f, -1.0f, -t},
      {0.0f, 1.0f, -t},
      {t, 0.0f, -1.0f},
      {t, 0.0f, 1.0f},
      {-t, 0.0f, -1.0f},
      {-t, 0.0f, 1.0f},
  }};
  verts.reserve(12);
  for (const Vec3f& v : raw) {
    verts.push_back(NormalizeOrFallback(v));
  }
  indices = {
      0, 11, 5, 0, 5,  1,  0,  1,  7,  0,  7, 10, 0, 10, 11,  //
      1, 5,  9, 5, 11, 4,  11, 10, 2,  10, 7, 6,  7, 1,  8,   //
      3, 9,  4, 3, 4,  2,  3,  2,  6,  3,  6, 8,  3, 8,  9,   //
      4, 9,  5, 2, 4,  11, 6,  2,  10, 8,  6, 7,  9, 8,  1,
  };
}

void SubdivideUnitSphere(std::vector<Vec3f>& verts, std::vector<std::uint32_t>& indices) {
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> midpoints;
  auto midpoint = [&](std::uint32_t a, std::uint32_t b) -> std::uint32_t {
    const auto key = std::make_pair(std::min(a, b), std::max(a, b));
    const auto it = midpoints.find(key);
    if (it != midpoints.end()) {
      return it->second;
    }
    const Vec3f mid = NormalizeOrFallback(Mul(Add(verts[a], verts[b]), 0.5f));
    const auto idx = static_cast<std::uint32_t>(verts.size());
    verts.push_back(mid);
    midpoints.emplace(key, idx);
    return idx;
  };

  std::vector<std::uint32_t> next;
  next.reserve(indices.size() * 4u);
  for (std::size_t i = 0; i + 2u < indices.size(); i += 3u) {
    const std::uint32_t a = indices[i];
    const std::uint32_t b = indices[i + 1u];
    const std::uint32_t c = indices[i + 2u];
    const std::uint32_t ab = midpoint(a, b);
    const std::uint32_t bc = midpoint(b, c);
    const std::uint32_t ca = midpoint(c, a);
    next.insert(next.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
  }
  indices = std::move(next);
}

Mat4f MakeTranslationRotateY(float ty, float angleRadians) {
  const float half = angleRadians * 0.5f;
  return ComposeTrsMatrix({0.0f, ty, 0.0f}, {0.0f, std::sin(half), 0.0f, std::cos(half)},
                          {1.0f, 1.0f, 1.0f});
}

Vec3f TransformDirection(const Mat4f& m, const Vec3f& d) {
  return {m.m[0] * d.x + m.m[4] * d.y + m.m[8] * d.z, m.m[1] * d.x + m.m[5] * d.y + m.m[9] * d.z,
          m.m[2] * d.x + m.m[6] * d.y + m.m[10] * d.z};
}

template <typename T>
void AppendAttributeOrFill(std::vector<T>& dst, const std::vector<T>& src, std::size_t baseCount,
                           std::size_t srcVertexCount, const T& fallback) {
  if (dst.empty() && src.empty()) {
    return;
  }
  if (dst.size() < baseCount) {
    dst.resize(baseCount, fallback);
  }
  if (src.size() == srcVertexCount) {
    dst.insert(dst.end(), src.begin(), src.end());
  } else {
    dst.resize(baseCount + srcVertexCount, fallback);
  }
}

void CopyFlatVertexAttributes(const GltfPrimitive& src, std::uint32_t idx, GltfPrimitive& dst) {
  if (src.uvs.size() == src.positions.size()) {
    dst.uvs.push_back(src.uvs[idx]);
  }
  if (src.colors.size() == src.positions.size()) {
    dst.colors.push_back(src.colors[idx]);
  }
  if (src.joints.size() == src.positions.size()) {
    dst.joints.push_back(src.joints[idx]);
  }
  if (src.weights.size() == src.positions.size()) {
    dst.weights.push_back(src.weights[idx]);
  }
}

}  // namespace

Box3f MeshBuilder::ComputeBounds(const GltfPrimitive& primitive) {
  Box3f box;
  for (const Vec3f& p : primitive.positions) {
    box.expand(p);
  }
  return box;
}

void MeshBuilder::ComputeSmoothNormals(GltfPrimitive& primitive) {
  primitive.normals.assign(primitive.positions.size(), {0.0f, 0.0f, 0.0f});
  for (std::size_t i = 0; i + 2u < primitive.indices.size(); i += 3u) {
    const std::uint32_t i0 = primitive.indices[i];
    const std::uint32_t i1 = primitive.indices[i + 1u];
    const std::uint32_t i2 = primitive.indices[i + 2u];
    if (i0 >= primitive.positions.size() || i1 >= primitive.positions.size() ||
        i2 >= primitive.positions.size()) {
      continue;
    }
    const Vec3f e1 = Sub(primitive.positions[i1], primitive.positions[i0]);
    const Vec3f e2 = Sub(primitive.positions[i2], primitive.positions[i0]);
    const Vec3f faceNormal = Cross(e1, e2);
    primitive.normals[i0] = Add(primitive.normals[i0], faceNormal);
    primitive.normals[i1] = Add(primitive.normals[i1], faceNormal);
    primitive.normals[i2] = Add(primitive.normals[i2], faceNormal);
  }
  for (Vec3f& n : primitive.normals) {
    n = NormalizeOrFallback(n);
  }
}

void MeshBuilder::ComputeFlatNormals(GltfPrimitive& primitive) {
  GltfPrimitive flat;
  flat.materialIndex = primitive.materialIndex;
  flat.positions.reserve(primitive.indices.size());
  flat.normals.reserve(primitive.indices.size());
  flat.indices.reserve(primitive.indices.size());

  const std::size_t vertexCount = primitive.positions.size();
  for (std::size_t i = 0; i + 2u < primitive.indices.size(); i += 3u) {
    const std::array<std::uint32_t, 3> tri = {primitive.indices[i], primitive.indices[i + 1u],
                                              primitive.indices[i + 2u]};
    if (tri[0] >= vertexCount || tri[1] >= vertexCount || tri[2] >= vertexCount) {
      continue;
    }
    const Vec3f normal =
        NormalizeOrFallback(Cross(Sub(primitive.positions[tri[1]], primitive.positions[tri[0]]),
                                  Sub(primitive.positions[tri[2]], primitive.positions[tri[0]])));
    for (const std::uint32_t idx : tri) {
      flat.indices.push_back(static_cast<std::uint32_t>(flat.positions.size()));
      flat.positions.push_back(primitive.positions[idx]);
      flat.normals.push_back(normal);
      CopyFlatVertexAttributes(primitive, idx, flat);
    }
  }
  flat.bounds = ComputeBounds(flat);
  primitive = std::move(flat);
}

void MeshBuilder::Transform(GltfPrimitive& primitive, const Mat4f& matrix) {
  for (Vec3f& p : primitive.positions) {
    p = TransformPoint(matrix, p);
  }
  for (Vec3f& n : primitive.normals) {
    n = NormalizeOrFallback(TransformDirection(matrix, n));
  }
  primitive.bounds = ComputeBounds(primitive);
}

void MeshBuilder::Append(GltfPrimitive& dst, const GltfPrimitive& src) {
  if (src.positions.empty()) {
    return;
  }
  const std::size_t baseCount = dst.positions.size();
  const auto baseVertex = static_cast<std::uint32_t>(baseCount);
  const std::size_t srcCount = src.positions.size();

  dst.positions.insert(dst.positions.end(), src.positions.begin(), src.positions.end());
  AppendAttributeOrFill(dst.normals, src.normals, baseCount, srcCount, Vec3f{0.0f, 1.0f, 0.0f});
  AppendAttributeOrFill(dst.uvs, src.uvs, baseCount, srcCount, Vec2f{0.0f, 0.0f});
  AppendAttributeOrFill(dst.colors, src.colors, baseCount, srcCount, Vec4f{1.0f, 1.0f, 1.0f, 1.0f});
  AppendAttributeOrFill(dst.joints, src.joints, baseCount, srcCount,
                        std::array<std::uint16_t, 4>{0, 0, 0, 0});
  AppendAttributeOrFill(dst.weights, src.weights, baseCount, srcCount,
                        Vec4f{0.0f, 0.0f, 0.0f, 0.0f});

  dst.indices.reserve(dst.indices.size() + src.indices.size());
  for (const std::uint32_t idx : src.indices) {
    dst.indices.push_back(baseVertex + idx);
  }
  dst.bounds = ComputeBounds(dst);
}

GltfMesh MeshBuilder::WrapAsMesh(GltfPrimitive primitive, std::string name,
                                 std::int32_t materialIndex) {
  if (materialIndex >= 0) {
    primitive.materialIndex = materialIndex;
  }
  if (!primitive.bounds.valid && !primitive.positions.empty()) {
    primitive.bounds = ComputeBounds(primitive);
  }
  GltfMesh mesh;
  mesh.name = std::move(name);
  mesh.bounds = primitive.bounds;
  mesh.primitives.push_back(std::move(primitive));
  return mesh;
}

GltfAsset MeshBuilder::WrapAsAsset(GltfMesh mesh, const GltfMaterial* material) {
  GltfAsset asset;
  if (material != nullptr) {
    asset.materials.push_back(*material);
    for (GltfPrimitive& prim : mesh.primitives) {
      if (prim.materialIndex < 0) {
        prim.materialIndex = 0;
      }
    }
  }
  asset.bounds = mesh.bounds;
  asset.meshes.push_back(std::move(mesh));

  GltfNode node;
  node.name = asset.meshes[0].name;
  node.meshIndex = 0;
  asset.nodes.push_back(std::move(node));

  GltfScene scene;
  scene.rootNodes = {0};
  asset.scenes.push_back(std::move(scene));
  asset.defaultScene = 0;
  return asset;
}

GltfPrimitive MeshBuilder::Cube(Vec3f size, Vec4f color) {
  const Vec3f clamped = ClampSize(size);
  const float hx = clamped.x * 0.5f;
  const float hy = clamped.y * 0.5f;
  const float hz = clamped.z * 0.5f;

  GltfPrimitive prim;
  PushQuad(prim, {-hx, -hy, hz}, {hx, -hy, hz}, {hx, hy, hz}, {-hx, hy, hz}, {0.0f, 0.0f, 1.0f},
           color);
  PushQuad(prim, {hx, -hy, -hz}, {-hx, -hy, -hz}, {-hx, hy, -hz}, {hx, hy, -hz},
           {0.0f, 0.0f, -1.0f}, color);
  PushQuad(prim, {hx, -hy, hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {hx, hy, hz}, {1.0f, 0.0f, 0.0f},
           color);
  PushQuad(prim, {-hx, -hy, -hz}, {-hx, -hy, hz}, {-hx, hy, hz}, {-hx, hy, -hz},
           {-1.0f, 0.0f, 0.0f}, color);
  PushQuad(prim, {-hx, hy, hz}, {hx, hy, hz}, {hx, hy, -hz}, {-hx, hy, -hz}, {0.0f, 1.0f, 0.0f},
           color);
  PushQuad(prim, {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, -hy, hz}, {-hx, -hy, hz},
           {0.0f, -1.0f, 0.0f}, color);
  prim.bounds = ComputeBounds(prim);
  return prim;
}

GltfPrimitive MeshBuilder::Ramp(Vec3f size, Vec4f color) {
  const Vec3f clamped = ClampSize(size);
  const float hx = clamped.x * 0.5f;
  const float hy = clamped.y * 0.5f;
  const float hz = clamped.z * 0.5f;

  const Vec3f blf = {-hx, -hy, -hz};
  const Vec3f brf = {hx, -hy, -hz};
  const Vec3f blb = {-hx, -hy, hz};
  const Vec3f brb = {hx, -hy, hz};
  const Vec3f tlb = {-hx, hy, hz};
  const Vec3f trb = {hx, hy, hz};

  GltfPrimitive prim;
  PushQuad(prim, blf, brf, brb, blb, {0.0f, -1.0f, 0.0f}, color);
  PushQuad(prim, blb, brb, trb, tlb, {0.0f, 0.0f, 1.0f}, color);
  const Vec3f slopeNormal = NormalizeOrFallback(Cross(Sub(tlb, blf), Sub(brf, blf)));
  PushQuad(prim, blf, tlb, trb, brf, slopeNormal, color);
  PushTriangle(prim, blf, blb, tlb, {-1.0f, 0.0f, 0.0f}, color);
  PushTriangle(prim, brf, trb, brb, {1.0f, 0.0f, 0.0f}, color);
  prim.bounds = ComputeBounds(prim);
  return prim;
}

GltfPrimitive MeshBuilder::RoundedBox(Vec3f size, float radius, std::uint32_t segments,
                                      Vec4f color) {
  const Vec3f clamped = ClampSize(size);
  const float minHalf = 0.5f * std::min({clamped.x, clamped.y, clamped.z});
  const float safeRadius = std::clamp(radius, 0.0f, minHalf);
  if (safeRadius <= 1e-6f) {
    return Cube(clamped, color);
  }
  const std::uint32_t clampedSegments = std::clamp(segments, 1u, 16u);
  const std::uint32_t gridN = clampedSegments * 2u;
  const Vec3f halfInner = {
      std::max(0.0f, clamped.x * 0.5f - safeRadius),
      std::max(0.0f, clamped.y * 0.5f - safeRadius),
      std::max(0.0f, clamped.z * 0.5f - safeRadius),
  };

  GltfPrimitive prim;
  for (int axis = 0; axis < 3; ++axis) {
    AddRoundedBoxFace(prim, halfInner, safeRadius, axis, 1.0f, gridN, color);
    AddRoundedBoxFace(prim, halfInner, safeRadius, axis, -1.0f, gridN, color);
  }
  prim.bounds = ComputeBounds(prim);
  return prim;
}

GltfPrimitive MeshBuilder::Cylinder(float radiusBottom, float radiusTop, float height,
                                    std::uint32_t radialSegments, Vec4f color) {
  const float rBot = std::max(0.0f, radiusBottom);
  const float rTop = std::max(0.0f, radiusTop);
  const float h = std::max(height, kMinExtent);
  const float halfH = h * 0.5f;
  const std::uint32_t segs = std::clamp(radialSegments, 3u, 128u);

  GltfPrimitive prim;
  const float slope = (rBot - rTop) / h;
  const auto sideStart = static_cast<std::uint32_t>(prim.positions.size());
  for (std::uint32_t i = 0; i <= segs; ++i) {
    const float u = static_cast<float>(i) / static_cast<float>(segs);
    const float angle = kTwoPi * u;
    const float cx = std::cos(angle);
    const float sz = std::sin(angle);
    const Vec3f normal = NormalizeOrFallback({cx, slope, sz});
    PushVertex(prim, {cx * rBot, -halfH, sz * rBot}, normal, {u, 1.0f}, color);
    PushVertex(prim, {cx * rTop, halfH, sz * rTop}, normal, {u, 0.0f}, color);
  }
  for (std::uint32_t i = 0; i < segs; ++i) {
    const std::uint32_t b0 = sideStart + i * 2u;
    const std::uint32_t t0 = b0 + 1u;
    const std::uint32_t b1 = b0 + 2u;
    const std::uint32_t t1 = b0 + 3u;
    if (rBot > 0.0f) {
      prim.indices.insert(prim.indices.end(), {b0, t0, b1});
    }
    if (rTop > 0.0f) {
      prim.indices.insert(prim.indices.end(), {b1, t0, t1});
    }
  }

  AddDiskCap(prim, -halfH, rBot, -1.0f, segs, color);
  AddDiskCap(prim, halfH, rTop, 1.0f, segs, color);
  prim.bounds = ComputeBounds(prim);
  return prim;
}

GltfPrimitive MeshBuilder::Cone(float radius, float height, std::uint32_t radialSegments,
                                Vec4f color) {
  return Cylinder(std::max(radius, kMinExtent), 0.0f, height, radialSegments, color);
}

GltfPrimitive MeshBuilder::LowPolyRock(float radius, std::uint32_t seed, std::uint32_t subdivisions,
                                       Vec4f color) {
  const float r = std::max(radius, kMinExtent);
  const std::uint32_t subdiv = std::clamp(subdivisions, 0u, 3u);

  std::vector<Vec3f> verts;
  std::vector<std::uint32_t> indices;
  BuildIcosahedron(verts, indices);
  for (std::uint32_t s = 0; s < subdiv; ++s) {
    SubdivideUnitSphere(verts, indices);
  }

  GltfPrimitive prim;
  prim.positions.reserve(verts.size());
  prim.uvs.reserve(verts.size());
  prim.colors.reserve(verts.size());
  for (std::size_t i = 0; i < verts.size(); ++i) {
    const float jitter = 0.78f + 0.36f * HashUnitFloat(seed, static_cast<std::uint32_t>(i));
    const Vec3f v = verts[i];
    const float yScale = v.y < 0.0f ? 0.68f : 0.88f;
    prim.positions.push_back({v.x * r * jitter, v.y * r * jitter * yScale, v.z * r * jitter});
    const float u = 0.5f + std::atan2(v.z, v.x) / kTwoPi;
    const float vCoord = 0.5f - std::asin(std::clamp(v.y, -1.0f, 1.0f)) / MathConstants<float>::kPi;
    prim.uvs.push_back({u, vCoord});
    prim.colors.push_back(color);
  }
  prim.indices = std::move(indices);
  ComputeFlatNormals(prim);
  return prim;
}

GltfPrimitive MeshBuilder::LowPolyTree(float height, float crownRadius, std::uint32_t seed,
                                       Vec4f trunkColor, Vec4f foliageColor) {
  const float h = std::max(height, kMinExtent);
  const float cr = std::max(crownRadius, kMinExtent);
  const float trunkHeight = h * 0.36f;
  const float trunkRadiusBottom = cr * 0.22f;
  const float trunkRadiusTop = cr * 0.14f;

  GltfPrimitive tree = Cylinder(trunkRadiusBottom, trunkRadiusTop, trunkHeight, 6u, trunkColor);
  Transform(tree, MakeTranslationRotateY(trunkHeight * 0.5f, 0.0f));
  ComputeFlatNormals(tree);

  const std::array<float, 3> tierBottom = {h * 0.28f, h * 0.50f, h * 0.70f};
  const std::array<float, 3> tierHeight = {h * 0.38f, h * 0.34f, h * 0.30f};
  const std::array<float, 3> tierRadius = {cr, cr * 0.78f, cr * 0.52f};

  for (std::size_t i = 0; i < 3u; ++i) {
    const float shade = 0.92f + 0.08f * static_cast<float>(i);
    const Vec4f tierColor = {
        std::min(1.0f, foliageColor.x * shade),
        std::min(1.0f, foliageColor.y * shade),
        std::min(1.0f, foliageColor.z * shade),
        foliageColor.w,
    };
    GltfPrimitive cone = Cone(tierRadius[i], tierHeight[i], 7u, tierColor);
    const float angle = HashUnitFloat(seed, static_cast<std::uint32_t>(i + 1u)) * kTwoPi;
    Transform(cone, MakeTranslationRotateY(tierBottom[i] + tierHeight[i] * 0.5f, angle));
    ComputeFlatNormals(cone);
    Append(tree, cone);
  }
  tree.bounds = ComputeBounds(tree);
  return tree;
}

}  // namespace donner::engine
