#include "donner/engine/render3d/Mesh.h"

#include <algorithm>
#include <cmath>

namespace donner::engine::render3d {

namespace {

bool IsUnitRange(float v) {
  return v >= 0.0f && v <= 1.0f;
}

bool IsValidColor(const Vector4f& v) {
  return IsUnitRange(v.x) && IsUnitRange(v.y) && IsUnitRange(v.z) && IsUnitRange(v.w);
}

}  // namespace

Aabb Aabb::transformed(const Matrix4f& worldFromModel) const {
  Aabb result;
  bool first = true;
  for (int i = 0; i < 8; ++i) {
    const Vector3f corner{(i & 1) ? max.x : min.x, (i & 2) ? max.y : min.y,
                          (i & 4) ? max.z : min.z};
    const Vector3f p = worldFromModel.transformPoint(corner);
    if (first) {
      result.min = p;
      result.max = p;
      first = false;
    } else {
      result.min = {std::min(result.min.x, p.x), std::min(result.min.y, p.y),
                    std::min(result.min.z, p.z)};
      result.max = {std::max(result.max.x, p.x), std::max(result.max.y, p.y),
                    std::max(result.max.z, p.z)};
    }
  }
  return result;
}

Expected<std::shared_ptr<const Mesh>, Render3DError> Mesh::Create(MeshData data,
                                                                  const Render3DLimits& limits) {
  if (data.vertices.empty() || data.indices.empty()) {
    return MakeError(Render3DErrorCode::InvalidArgument, "mesh has no vertices or no indices");
  }
  if (data.vertices.size() > limits.maxVerticesPerMesh) {
    return MakeError(Render3DErrorCode::LimitExceeded, "mesh has too many vertices");
  }
  if (data.indices.size() > limits.maxIndicesPerMesh) {
    return MakeError(Render3DErrorCode::LimitExceeded, "mesh has too many indices");
  }
  if (data.indices.size() % 3 != 0) {
    return MakeError(Render3DErrorCode::InvalidArgument, "index count is not a multiple of three");
  }
  const size_t vertexCount = data.vertices.size();
  for (uint32_t index : data.indices) {
    if (index >= vertexCount) {
      return MakeError(Render3DErrorCode::InvalidArgument, "index out of range");
    }
  }

  auto mesh = std::shared_ptr<Mesh>(new Mesh());
  Aabb bounds{data.vertices[0].position, data.vertices[0].position};
  for (MeshVertex& v : data.vertices) {
    if (!v.position.isFinite() || !v.normal.isFinite() || !std::isfinite(v.uv.x) ||
        !std::isfinite(v.uv.y)) {
      return MakeError(Render3DErrorCode::InvalidArgument, "vertex has a non-finite value");
    }
    if (!IsValidColor(v.color)) {
      return MakeError(Render3DErrorCode::InvalidArgument, "vertex color is outside [0, 1]");
    }
    if (v.normal.length() < 1e-6f) {
      return MakeError(Render3DErrorCode::InvalidArgument, "vertex normal has zero length");
    }
    v.normal = v.normal.normalized();
    bounds.min = {std::min(bounds.min.x, v.position.x), std::min(bounds.min.y, v.position.y),
                  std::min(bounds.min.z, v.position.z)};
    bounds.max = {std::max(bounds.max.x, v.position.x), std::max(bounds.max.y, v.position.y),
                  std::max(bounds.max.z, v.position.z)};
  }
  mesh->vertices_ = std::move(data.vertices);
  mesh->indices_ = std::move(data.indices);
  mesh->bounds_ = bounds;
  return std::shared_ptr<const Mesh>(std::move(mesh));
}

}  // namespace donner::engine::render3d
