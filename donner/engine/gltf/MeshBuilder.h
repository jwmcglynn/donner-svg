#pragma once
/// @file

#include <cstdint>
#include <string>

#include "donner/engine/gltf/GltfTypes.h"

namespace donner::engine {

/**
 * Procedural 3D mesh generator for tiles, simple props, and test assets.
 *
 * Every builder emits an indexed triangle primitive with positions, unit-length outward normals,
 * primary UVs, linear RGBA vertex colors, counter-clockwise triangle winding, and a computed
 * local \ref Box3f.
 */
class MeshBuilder {
public:
  /// Computes the axis-aligned bounding box of \p primitive from its vertex positions.
  [[nodiscard]] static Box3f ComputeBounds(const GltfPrimitive& primitive);

  /// Computes area-weighted smooth vertex normals from `positions` and `indices`.
  static void ComputeSmoothNormals(GltfPrimitive& primitive);

  /// Splits shared vertices per triangle and assigns exact flat face normals.
  static void ComputeFlatNormals(GltfPrimitive& primitive);

  /// Transforms vertex positions and normals in-place by \p matrix and updates `bounds`.
  static void Transform(GltfPrimitive& primitive, const Mat4f& matrix);

  /// Appends all geometry from \p src into \p dst, offsetting indices and expanding `bounds`.
  static void Append(GltfPrimitive& dst, const GltfPrimitive& src);

  /// Wraps a single primitive into a \ref GltfMesh with computed bounds.
  [[nodiscard]] static GltfMesh WrapAsMesh(GltfPrimitive primitive, std::string name = {},
                                           std::int32_t materialIndex = -1);

  /// Wraps a \ref GltfMesh (and optional \ref GltfMaterial) into a single-node \ref GltfAsset.
  [[nodiscard]] static GltfAsset WrapAsAsset(GltfMesh mesh, const GltfMaterial* material = nullptr);

  /**
   * Builds an axis-aligned box centered at the origin with extent \p size.
   *
   * @param size Full width (X), height (Y), and depth (Z). Non-positive values clamp to 1e-4.
   * @param color Linear RGBA vertex color.
   */
  [[nodiscard]] static GltfPrimitive Cube(Vec3f size = {1.0f, 1.0f, 1.0f},
                                          Vec4f color = {1.0f, 1.0f, 1.0f, 1.0f});

  /**
   * Builds a right-triangular ramp tile centered at the origin within extent \p size.
   *
   * The slope rises from `-Z` (at `y = -size.y / 2`) to `+Z` (at `y = +size.y / 2`).
   *
   * @param size Full width (X), height (Y), and depth (Z).
   * @param color Linear RGBA vertex color.
   */
  [[nodiscard]] static GltfPrimitive Ramp(Vec3f size = {1.0f, 1.0f, 1.0f},
                                          Vec4f color = {1.0f, 1.0f, 1.0f, 1.0f});

  /**
   * Builds a beveled box centered at the origin with extent \p size and corner \p radius.
   *
   * @param size Full width (X), height (Y), and depth (Z).
   * @param radius Corner bevel radius, clamped to half the smallest dimension.
   * @param segments Subdivisions per bevel edge (clamped to `[1, 16]`).
   * @param color Linear RGBA vertex color.
   */
  [[nodiscard]] static GltfPrimitive RoundedBox(Vec3f size = {1.0f, 1.0f, 1.0f},
                                                float radius = 0.1f, std::uint32_t segments = 3,
                                                Vec4f color = {1.0f, 1.0f, 1.0f, 1.0f});

  /**
   * Builds a capped cylinder or frustum centered vertically at the origin (`y` in `[-h/2, h/2]`).
   *
   * @param radiusBottom Radius at `y = -height / 2`.
   * @param radiusTop Radius at `y = +height / 2`.
   * @param height Total height along Y.
   * @param radialSegments Sides around the circumference (clamped to `[3, 128]`).
   * @param color Linear RGBA vertex color.
   */
  [[nodiscard]] static GltfPrimitive Cylinder(float radiusBottom = 0.5f, float radiusTop = 0.5f,
                                              float height = 1.0f,
                                              std::uint32_t radialSegments = 16,
                                              Vec4f color = {1.0f, 1.0f, 1.0f, 1.0f});

  /**
   * Builds a capped cone centered vertically at the origin (base at `-h/2`, apex at `+h/2`).
   *
   * @param radius Base radius at `y = -height / 2`.
   * @param height Total height along Y.
   * @param radialSegments Sides around the circumference (clamped to `[3, 128]`).
   * @param color Linear RGBA vertex color.
   */
  [[nodiscard]] static GltfPrimitive Cone(float radius = 0.5f, float height = 1.0f,
                                          std::uint32_t radialSegments = 16,
                                          Vec4f color = {1.0f, 1.0f, 1.0f, 1.0f});

  /**
   * Builds a deterministic faceted low-poly rock centered at the origin.
   *
   * @param radius Nominal radius before per-vertex variation.
   * @param seed Deterministic PRNG seed for vertex displacement.
   * @param subdivisions Icosphere subdivision level (clamped to `[0, 3]`).
   * @param color Linear RGBA vertex color.
   */
  [[nodiscard]] static GltfPrimitive LowPolyRock(float radius = 0.5f, std::uint32_t seed = 1,
                                                 std::uint32_t subdivisions = 1,
                                                 Vec4f color = {0.55f, 0.56f, 0.60f, 1.0f});

  /**
   * Builds a stylized low-poly tree resting on `y = 0` with top at `y = height`.
   *
   * @param height Total height from trunk base to crown tip.
   * @param crownRadius Maximum foliage radius.
   * @param seed Deterministic PRNG seed for tier rotation and subtle variation.
   * @param trunkColor Linear RGBA vertex color for the trunk.
   * @param foliageColor Linear RGBA vertex color for the foliage tiers.
   */
  [[nodiscard]] static GltfPrimitive LowPolyTree(float height = 2.0f, float crownRadius = 0.7f,
                                                 std::uint32_t seed = 1,
                                                 Vec4f trunkColor = {0.42f, 0.27f, 0.16f, 1.0f},
                                                 Vec4f foliageColor = {0.22f, 0.52f, 0.26f, 1.0f});
};

}  // namespace donner::engine
