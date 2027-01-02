#pragma once
/// @file
/// Error values, limits and mesh data of \ref donner::engine::render3d.

#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/render3d/Math3d.h"

namespace donner::engine::render3d {

/// Category of a \ref Render3DError.
enum class Render3DErrorCode : uint8_t {
  InvalidArgument,  //!< A value is malformed: not finite, out of range, or inconsistent.
  LimitExceeded,    //!< A count or size is larger than the configured limit.
  NotFound,         //!< A referenced object, file or name does not exist.
  ParseError,       //!< Input text could not be parsed.
  IoError,          //!< A file could not be read or written.
};

/// Ostream output. @param os Stream. @param code Error code.
inline std::ostream& operator<<(std::ostream& os, Render3DErrorCode code) {
  switch (code) {
    case Render3DErrorCode::InvalidArgument: return os << "InvalidArgument";
    case Render3DErrorCode::LimitExceeded: return os << "LimitExceeded";
    case Render3DErrorCode::NotFound: return os << "NotFound";
    case Render3DErrorCode::ParseError: return os << "ParseError";
    case Render3DErrorCode::IoError: return os << "IoError";
  }
  return os << "Unknown";
}

/// Error returned by fallible render3d operations.
struct Render3DError {
  Render3DErrorCode code = Render3DErrorCode::InvalidArgument;  //!< Category.
  std::string message;                                          //!< Human-readable detail.

  /// Ostream output. @param os Stream. @param e Error.
  friend std::ostream& operator<<(std::ostream& os, const Render3DError& e) {
    return os << e.code << ": " << e.message;
  }
};

/// Shorthand for an error result. @param code Category. @param message Detail.
inline Unexpected<Render3DError> MakeError(Render3DErrorCode code, std::string message) {
  return Unexpected(Render3DError{code, std::move(message)});
}

/// Hard caps on everything a caller or a loaded file can ask for. Checked before memory is taken.
struct Render3DLimits {
  uint32_t maxVerticesPerMesh = 1u << 20;    //!< Vertices in one mesh.
  uint32_t maxIndicesPerMesh = 3u << 20;     //!< Indices in one mesh (three per triangle).
  uint32_t maxInstances = 65536;             //!< Mesh instances in one scene.
  uint32_t maxCards = 4096;                  //!< SVG cards in one scene.
  uint32_t maxDecals = 64;                   //!< SVG decals in one scene.
  uint32_t maxImageDimension = 8192;         //!< Width or height of the output image.
  uint64_t maxSamplesPerFrame = 48u << 20;   //!< Output pixels times samples per pixel.
  uint32_t maxTextureDimension = 4096;       //!< Width or height of one texture.
  uint32_t maxShadowMapSize = 4096;          //!< Shadow map edge length in texels.
  uint32_t maxSamplesPerAxis = 4;            //!< Supersampling grid edge (4 gives 16 samples).
  float maxOutlineWidthPx = 16.0f;           //!< Outline width in output pixels.
  uint32_t maxSvgTextures = 1024;            //!< SVG documents held by one cache.
  uint64_t maxSvgTextureBytes = 256u << 20;  //!< Total RGBA bytes held by one SVG cache.
};

/// One mesh vertex: position, normal, color and texture coordinate.
struct MeshVertex {
  Vector3f position;                          //!< Model-space position.
  Vector3f normal = {0.0f, 1.0f, 0.0f};       //!< Model-space normal; normalized on creation.
  Vector4f color = {1.0f, 1.0f, 1.0f, 1.0f};  //!< Straight-alpha RGBA color in [0, 1].
  Vector2f uv;                                //!< Texture coordinate.
};

/// Plain mesh description: vertices and a triangle list of indices.
struct MeshData {
  std::vector<MeshVertex> vertices;  //!< Vertices.
  std::vector<uint32_t> indices;     //!< Triangle list; three indices per triangle.
};

/// Axis-aligned bounding box.
struct Aabb {
  Vector3f min = {0, 0, 0};  //!< Minimum corner.
  Vector3f max = {0, 0, 0};  //!< Maximum corner.

  /// Box that contains this box transformed by \p worldFromModel. @param worldFromModel Transform.
  Aabb transformed(const Matrix4f& worldFromModel) const;
};

/// Validated, immutable mesh. Create with \ref Mesh::Create; share between instances.
class Mesh {
public:
  /**
   * Validates \p data and builds a mesh. Refuses non-finite values, out-of-range indices, index
   * counts that are not a multiple of three, and counts above \p limits.
   *
   * @param data Mesh description; moved in.
   * @param limits Limits to enforce.
   */
  static Expected<std::shared_ptr<const Mesh>, Render3DError> Create(
      MeshData data, const Render3DLimits& limits = {});

  /// Vertices.
  const std::vector<MeshVertex>& vertices() const { return vertices_; }
  /// Triangle-list indices.
  const std::vector<uint32_t>& indices() const { return indices_; }
  /// Number of triangles.
  size_t triangleCount() const { return indices_.size() / 3; }
  /// Model-space bounds.
  const Aabb& bounds() const { return bounds_; }

private:
  Mesh() = default;

  std::vector<MeshVertex> vertices_;
  std::vector<uint32_t> indices_;
  Aabb bounds_;
};

}  // namespace donner::engine::render3d
