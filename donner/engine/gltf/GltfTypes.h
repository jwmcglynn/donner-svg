#pragma once
/// @file

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <ostream>
#include <string>
#include <vector>

namespace donner::engine {

/// 2D single-precision floating-point vector.
struct Vec2f {
  float x = 0.0f;  //!< X component.
  float y = 0.0f;  //!< Y component.

  /// Equality operator.
  bool operator==(const Vec2f&) const = default;
};

/// 3D single-precision floating-point vector.
struct Vec3f {
  float x = 0.0f;  //!< X component.
  float y = 0.0f;  //!< Y component.
  float z = 0.0f;  //!< Z component.

  /// Equality operator.
  bool operator==(const Vec3f&) const = default;
};

/// 4D single-precision floating-point vector (also used for linear RGBA color).
struct Vec4f {
  float x = 0.0f;  //!< X / red component.
  float y = 0.0f;  //!< Y / green component.
  float z = 0.0f;  //!< Z / blue component.
  float w = 0.0f;  //!< W / alpha component.

  /// Equality operator.
  bool operator==(const Vec4f&) const = default;
};

/// Unit quaternion stored in glTF `(x, y, z, w)` order.
struct Quatf {
  float x = 0.0f;  //!< Imaginary i component.
  float y = 0.0f;  //!< Imaginary j component.
  float z = 0.0f;  //!< Imaginary k component.
  float w = 1.0f;  //!< Real scalar component.

  /// Equality operator.
  bool operator==(const Quatf&) const = default;
};

/// Column-major 4x4 matrix following glTF 2.0 convention (`m[col * 4 + row]`).
struct Mat4f {
  /// Matrix entries in column-major order, defaulting to the identity matrix.
  std::array<float, 16> m = {
      1.0f, 0.0f, 0.0f, 0.0f,  //
      0.0f, 1.0f, 0.0f, 0.0f,  //
      0.0f, 0.0f, 1.0f, 0.0f,  //
      0.0f, 0.0f, 0.0f, 1.0f,
  };

  /// Returns the 4x4 identity matrix.
  static constexpr Mat4f Identity() { return Mat4f{}; }

  /// Equality operator.
  bool operator==(const Mat4f&) const = default;
};

/// Axis-aligned 3D bounding box.
struct Box3f {
  Vec3f min = {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
               std::numeric_limits<float>::infinity()};  //!< Minimum corner.
  Vec3f max = {-std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
               -std::numeric_limits<float>::infinity()};  //!< Maximum corner.
  bool valid = false;                                     //!< True once at least one point added.

  /// Expands this box to include \p point.
  void expand(const Vec3f& point) {
    if (!valid) {
      min = point;
      max = point;
      valid = true;
      return;
    }
    min.x = std::min(min.x, point.x);
    min.y = std::min(min.y, point.y);
    min.z = std::min(min.z, point.z);
    max.x = std::max(max.x, point.x);
    max.y = std::max(max.y, point.y);
    max.z = std::max(max.z, point.z);
  }

  /// Expands this box to include \p other when \p other is valid.
  void expand(const Box3f& other) {
    if (!other.valid) {
      return;
    }
    expand(other.min);
    expand(other.max);
  }

  /// Returns the extent (`max - min`), or `{0, 0, 0}` if invalid.
  [[nodiscard]] Vec3f size() const {
    if (!valid) {
      return {};
    }
    return {max.x - min.x, max.y - min.y, max.z - min.z};
  }

  /// Returns the midpoint of the box, or `{0, 0, 0}` if invalid.
  [[nodiscard]] Vec3f center() const {
    if (!valid) {
      return {};
    }
    return {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f};
  }

  /// Equality operator.
  bool operator==(const Box3f&) const = default;
};

/// Multiplies two column-major 4x4 matrices (`lhs * rhs`).
[[nodiscard]] inline Mat4f MultiplyMat4(const Mat4f& lhs, const Mat4f& rhs) {
  Mat4f out{};
  for (int col = 0; col < 4; ++col) {
    for (int row = 0; row < 4; ++row) {
      float sum = 0.0f;
      for (int k = 0; k < 4; ++k) {
        sum += lhs.m[static_cast<std::size_t>(k * 4 + row)] *
               rhs.m[static_cast<std::size_t>(col * 4 + k)];
      }
      out.m[static_cast<std::size_t>(col * 4 + row)] = sum;
    }
  }
  return out;
}

/// Transforms a 3D point by a column-major 4x4 matrix (assuming w = 1).
[[nodiscard]] inline Vec3f TransformPoint(const Mat4f& matrix, const Vec3f& point) {
  const float x =
      matrix.m[0] * point.x + matrix.m[4] * point.y + matrix.m[8] * point.z + matrix.m[12];
  const float y =
      matrix.m[1] * point.x + matrix.m[5] * point.y + matrix.m[9] * point.z + matrix.m[13];
  const float z =
      matrix.m[2] * point.x + matrix.m[6] * point.y + matrix.m[10] * point.z + matrix.m[14];
  const float w =
      matrix.m[3] * point.x + matrix.m[7] * point.y + matrix.m[11] * point.z + matrix.m[15];
  if (w != 0.0f && w != 1.0f) {
    const float invW = 1.0f / w;
    return {x * invW, y * invW, z * invW};
  }
  return {x, y, z};
}

/// Composes a glTF TRS transform (`T * R * S`) into a column-major 4x4 matrix.
[[nodiscard]] inline Mat4f ComposeTrsMatrix(const Vec3f& translation, const Quatf& rotation,
                                            const Vec3f& scale) {
  const float lenSq = rotation.x * rotation.x + rotation.y * rotation.y + rotation.z * rotation.z +
                      rotation.w * rotation.w;
  float qx = rotation.x;
  float qy = rotation.y;
  float qz = rotation.z;
  float qw = rotation.w;
  if (lenSq > 0.0f) {
    const float invLen = 1.0f / std::sqrt(lenSq);
    qx *= invLen;
    qy *= invLen;
    qz *= invLen;
    qw *= invLen;
  } else {
    qx = 0.0f;
    qy = 0.0f;
    qz = 0.0f;
    qw = 1.0f;
  }

  const float xx = qx * qx;
  const float yy = qy * qy;
  const float zz = qz * qz;
  const float xy = qx * qy;
  const float xz = qx * qz;
  const float yz = qy * qz;
  const float wx = qw * qx;
  const float wy = qw * qy;
  const float wz = qw * qz;

  Mat4f out{};
  out.m[0] = (1.0f - 2.0f * (yy + zz)) * scale.x;
  out.m[1] = (2.0f * (xy + wz)) * scale.x;
  out.m[2] = (2.0f * (xz - wy)) * scale.x;
  out.m[3] = 0.0f;

  out.m[4] = (2.0f * (xy - wz)) * scale.y;
  out.m[5] = (1.0f - 2.0f * (xx + zz)) * scale.y;
  out.m[6] = (2.0f * (yz + wx)) * scale.y;
  out.m[7] = 0.0f;

  out.m[8] = (2.0f * (xz + wy)) * scale.z;
  out.m[9] = (2.0f * (yz - wx)) * scale.z;
  out.m[10] = (1.0f - 2.0f * (xx + yy)) * scale.z;
  out.m[11] = 0.0f;

  out.m[12] = translation.x;
  out.m[13] = translation.y;
  out.m[14] = translation.z;
  out.m[15] = 1.0f;
  return out;
}

/// Transforms an axis-aligned bounding box by \p matrix, returning the enclosing AABB.
[[nodiscard]] inline Box3f TransformBox3(const Mat4f& matrix, const Box3f& box) {
  if (!box.valid) {
    return {};
  }
  Box3f out;
  for (int ix = 0; ix < 2; ++ix) {
    for (int iy = 0; iy < 2; ++iy) {
      for (int iz = 0; iz < 2; ++iz) {
        const Vec3f corner = {
            ix == 0 ? box.min.x : box.max.x,
            iy == 0 ? box.min.y : box.max.y,
            iz == 0 ? box.min.z : box.max.z,
        };
        out.expand(TransformPoint(matrix, corner));
      }
    }
  }
  return out;
}

/// Material alpha rendering mode (glTF 2.0 `material.alphaMode`).
enum class GltfAlphaMode : std::uint8_t {
  Opaque,  //!< Fully opaque (`OPAQUE`).
  Mask,    //!< Binary alpha test against `alphaCutoff` (`MASK`).
  Blend,   //!< Standard alpha blending (`BLEND`).
};

/// Decoded or raw image referenced by a glTF texture.
struct GltfImage {
  std::string name;                        //!< Optional glTF image name.
  std::string mimeType;                    //!< Detected or declared MIME type (`image/png`, etc.).
  std::uint32_t width = 0;                 //!< Decoded width in pixels (0 if not decoded).
  std::uint32_t height = 0;                //!< Decoded height in pixels (0 if not decoded).
  std::vector<std::uint8_t> rgba;          //!< Tightly packed RGBA8 pixel data when decoded.
  std::vector<std::uint8_t> encodedBytes;  //!< Original PNG/JPEG bytes when `decodeImages` is off.
};

/// Texture sampler parameters using glTF / WebGL enum constants.
struct GltfSampler {
  std::string name;            //!< Optional sampler name.
  std::int32_t magFilter = 0;  //!< 0 if unspecified, or GL_NEAREST (9728) / GL_LINEAR (9729).
  std::int32_t minFilter = 0;  //!< 0 if unspecified, or GL_* min filter enum.
  std::int32_t wrapS = 10497;  //!< Wrap mode S (default GL_REPEAT = 10497).
  std::int32_t wrapT = 10497;  //!< Wrap mode T (default GL_REPEAT = 10497).
};

/// Texture binding pairing an image and an optional sampler.
struct GltfTexture {
  std::string name;                //!< Optional texture name.
  std::int32_t imageIndex = -1;    //!< Index into \ref GltfAsset::images, or -1.
  std::int32_t samplerIndex = -1;  //!< Index into \ref GltfAsset::samplers, or -1.
};

/// PBR metallic-roughness material properties.
struct GltfMaterial {
  std::string name;                                  //!< Optional material name.
  Vec4f baseColorFactor = {1.0f, 1.0f, 1.0f, 1.0f};  //!< Linear RGBA base color multiplier.
  std::int32_t baseColorTexture = -1;                //!< Index into \ref GltfAsset::textures.
  std::int32_t baseColorTexCoord = 0;                //!< UV set index for base color texture.
  float metallicFactor = 1.0f;                       //!< Metallic factor in [0, 1].
  float roughnessFactor = 1.0f;                      //!< Roughness factor in [0, 1].
  Vec3f emissiveFactor = {0.0f, 0.0f, 0.0f};         //!< Linear RGB emissive multiplier.
  GltfAlphaMode alphaMode = GltfAlphaMode::Opaque;   //!< Alpha blending/masking mode.
  float alphaCutoff = 0.5f;                          //!< Cutoff threshold for `Mask` mode.
  bool doubleSided = false;                          //!< True to disable backface culling.
};

/// Plain indexed triangle mesh primitive.
struct GltfPrimitive {
  std::vector<Vec3f> positions;  //!< Vertex positions (object space).
  std::vector<Vec3f> normals;    //!< Vertex normals (computed if missing).
  std::vector<Vec2f> uvs;        //!< Primary texture coordinates (`TEXCOORD_0`).
  std::vector<Vec4f> colors;     //!< Linear RGBA vertex colors (`COLOR_0`).
  std::vector<std::array<std::uint16_t, 4>> joints;  //!< Skinning joint indices (`JOINTS_0`).
  std::vector<Vec4f> weights;                        //!< Skinning joint weights (`WEIGHTS_0`).
  std::vector<std::uint32_t> indices;                //!< Triangle vertex indices (multiple of 3).
  std::int32_t materialIndex = -1;                   //!< Index into \ref GltfAsset::materials.
  Box3f bounds;                                      //!< Local axis-aligned bounding box.
};

/// Collection of mesh primitives sharing a local coordinate space.
struct GltfMesh {
  std::string name;                       //!< Optional mesh name.
  std::vector<GltfPrimitive> primitives;  //!< Renderable triangle primitives.
  Box3f bounds;                           //!< Union bounding box of all primitives.
};

/// Scene graph node with transform, optional mesh, optional skin, and child list.
struct GltfNode {
  std::string name;                        //!< Optional node name.
  std::int32_t parent = -1;                //!< Parent node index, or -1 if root.
  std::vector<std::int32_t> children;      //!< Direct child node indices.
  std::int32_t meshIndex = -1;             //!< Index into \ref GltfAsset::meshes, or -1.
  std::int32_t skinIndex = -1;             //!< Index into \ref GltfAsset::skins, or -1.
  bool hasMatrix = false;                  //!< True when authored as a 4x4 matrix instead of TRS.
  Vec3f translation = {0.0f, 0.0f, 0.0f};  //!< Local translation.
  Quatf rotation = {0.0f, 0.0f, 0.0f, 1.0f};  //!< Local rotation quaternion.
  Vec3f scale = {1.0f, 1.0f, 1.0f};           //!< Local scale.
  Mat4f localMatrix = Mat4f::Identity();      //!< Local transform matrix (`matrix` or `T * R * S`).
  Mat4f worldMatrix = Mat4f::Identity();      //!< Accumulated world transform matrix.
};

/// Skeletal skin binding a joint list to inverse bind matrices.
struct GltfSkin {
  std::string name;                        //!< Optional skin name.
  std::int32_t skeletonRoot = -1;          //!< Optional common skeleton root node index, or -1.
  std::vector<std::int32_t> joints;        //!< Node indices of joints.
  std::vector<Mat4f> inverseBindMatrices;  //!< One column-major inverse bind matrix per joint.
};

/// Keyframe interpolation algorithm (glTF 2.0 `animation.sampler.interpolation`).
enum class GltfAnimationInterpolation : std::uint8_t {
  Linear,       //!< Linear or spherical-linear interpolation (`LINEAR`).
  Step,         //!< Constant step interpolation (`STEP`).
  CubicSpline,  //!< Hermite cubic spline with in/out tangents (`CUBICSPLINE`).
};

/// Animated node property target (glTF 2.0 `animation.channel.target.path`).
enum class GltfAnimationPath : std::uint8_t {
  Translation,  //!< `translation` (3 floats per value).
  Rotation,     //!< `rotation` (4 floats per value, xyzw quaternion).
  Scale,        //!< `scale` (3 floats per value).
  Weights,      //!< `weights` (morph target weights).
};

/// Keyframe time/value track for an animation channel.
struct GltfAnimationSampler {
  GltfAnimationInterpolation interpolation =
      GltfAnimationInterpolation::Linear;  //!< Interpolation mode.
  std::vector<float> inputTimes;           //!< Keyframe timestamps in seconds.
  std::vector<float> outputValues;         //!< Flattened float keyframe values.
  std::uint32_t outputComponents = 0;      //!< Floats per value (3 for T/S, 4 for R, etc.).
};

/// Connects an animation sampler to a node property.
struct GltfAnimationChannel {
  std::int32_t samplerIndex = -1;                           //!< Index into animation's samplers.
  std::int32_t targetNode = -1;                             //!< Target node index, or -1.
  GltfAnimationPath path = GltfAnimationPath::Translation;  //!< Animated property path.
};

/// Named keyframe animation clip.
struct GltfAnimation {
  std::string name;                            //!< Optional animation name.
  std::vector<GltfAnimationSampler> samplers;  //!< Keyframe tracks.
  std::vector<GltfAnimationChannel> channels;  //!< Node target bindings.
  float durationSeconds = 0.0f;                //!< Maximum keyframe timestamp in seconds.
};

/// Scene listing top-level root nodes.
struct GltfScene {
  std::string name;                     //!< Optional scene name.
  std::vector<std::int32_t> rootNodes;  //!< Top-level node indices.
};

/// Complete loaded or constructed glTF 2.0 asset.
struct GltfAsset {
  std::vector<GltfScene> scenes;          //!< Defined scenes.
  std::int32_t defaultScene = -1;         //!< Default scene index, or -1 if none.
  std::vector<GltfNode> nodes;            //!< Scene graph nodes.
  std::vector<GltfMesh> meshes;           //!< Meshes.
  std::vector<GltfMaterial> materials;    //!< Materials.
  std::vector<GltfTexture> textures;      //!< Textures.
  std::vector<GltfSampler> samplers;      //!< Texture samplers.
  std::vector<GltfImage> images;          //!< Decoded or raw images.
  std::vector<GltfSkin> skins;            //!< Skeletal skins.
  std::vector<GltfAnimation> animations;  //!< Keyframe animations.
  Box3f bounds;                           //!< World-space bounding box of the asset.
};

/// Stream formatters for diagnostics and test output.
inline std::ostream& operator<<(std::ostream& os, const Vec2f& v) {
  return os << "(" << v.x << ", " << v.y << ")";
}

inline std::ostream& operator<<(std::ostream& os, const Vec3f& v) {
  return os << "(" << v.x << ", " << v.y << ", " << v.z << ")";
}

inline std::ostream& operator<<(std::ostream& os, const Vec4f& v) {
  return os << "(" << v.x << ", " << v.y << ", " << v.z << ", " << v.w << ")";
}

inline std::ostream& operator<<(std::ostream& os, const Quatf& q) {
  return os << "(" << q.x << ", " << q.y << ", " << q.z << ", " << q.w << ")";
}

inline std::ostream& operator<<(std::ostream& os, const Box3f& b) {
  if (!b.valid) {
    return os << "Box3f(invalid)";
  }
  return os << "Box3f(min=" << b.min << ", max=" << b.max << ")";
}

inline std::ostream& operator<<(std::ostream& os, GltfAlphaMode mode) {
  switch (mode) {
    case GltfAlphaMode::Opaque: return os << "Opaque";
    case GltfAlphaMode::Mask: return os << "Mask";
    case GltfAlphaMode::Blend: return os << "Blend";
  }
  return os << "Unknown";
}

inline std::ostream& operator<<(std::ostream& os, GltfAnimationInterpolation interp) {
  switch (interp) {
    case GltfAnimationInterpolation::Linear: return os << "Linear";
    case GltfAnimationInterpolation::Step: return os << "Step";
    case GltfAnimationInterpolation::CubicSpline: return os << "CubicSpline";
  }
  return os << "Unknown";
}

inline std::ostream& operator<<(std::ostream& os, GltfAnimationPath path) {
  switch (path) {
    case GltfAnimationPath::Translation: return os << "Translation";
    case GltfAnimationPath::Rotation: return os << "Rotation";
    case GltfAnimationPath::Scale: return os << "Scale";
    case GltfAnimationPath::Weights: return os << "Weights";
  }
  return os << "Unknown";
}

}  // namespace donner::engine
