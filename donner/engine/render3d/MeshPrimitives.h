#pragma once
/// @file
/// Flat-shaded primitive meshes for stage building, previews and tests.

#include <cstdint>

#include "donner/engine/render3d/Mesh.h"

namespace donner::engine::render3d {

/**
 * Box with its base centered on the origin: x and z span `[-size/2, size/2]`, y spans
 * `[0, size.y]`.
 *
 * @param size Edge lengths.
 * @param topColor Color of the upward face.
 * @param sideColor Color of the other five faces.
 */
MeshData MakeBox(const Vector3f& size, const Vector4f& topColor, const Vector4f& sideColor);

/**
 * Cone standing on the origin, apex at `(0, height, 0)`.
 *
 * @param radius Base radius.
 * @param height Height.
 * @param segments Number of sides, clamped to [3, 64].
 * @param color Color.
 */
MeshData MakeCone(float radius, float height, uint32_t segments, const Vector4f& color);

/**
 * Cylinder standing on the origin.
 *
 * @param radius Radius.
 * @param height Height.
 * @param segments Number of sides, clamped to [3, 64].
 * @param color Color.
 */
MeshData MakeCylinder(float radius, float height, uint32_t segments, const Vector4f& color);

/**
 * Low-poly rock: a subdivided icosahedron with seeded jitter, squashed vertically and resting on
 * the origin. The same seed gives the same rock on every platform.
 *
 * @param radius Approximate radius.
 * @param seed Shape seed.
 * @param color Color.
 */
MeshData MakeRock(float radius, uint32_t seed, const Vector4f& color);

/**
 * Horizontal quad at y = 0 facing up, centered on the origin, with UVs spanning [0, 1].
 *
 * @param width Extent along x.
 * @param depth Extent along z.
 * @param color Color.
 */
MeshData MakePlane(float width, float depth, const Vector4f& color);

}  // namespace donner::engine::render3d
