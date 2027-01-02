#include "donner/engine/gltf/MeshBuilder.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>

namespace donner::engine {
namespace {

using ::testing::FloatNear;
using ::testing::Gt;
using ::testing::Le;
using ::testing::SizeIs;

void ExpectValidTrianglePrimitive(const GltfPrimitive& prim) {
  EXPECT_FALSE(prim.positions.empty());
  EXPECT_EQ(prim.normals.size(), prim.positions.size());
  EXPECT_EQ(prim.uvs.size(), prim.positions.size());
  EXPECT_EQ(prim.colors.size(), prim.positions.size());
  EXPECT_FALSE(prim.indices.empty());
  EXPECT_EQ(prim.indices.size() % 3u, 0u);
  EXPECT_TRUE(prim.bounds.valid);

  for (const Vec3f& p : prim.positions) {
    EXPECT_TRUE(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
    EXPECT_GE(p.x, prim.bounds.min.x - 1e-5f);
    EXPECT_LE(p.x, prim.bounds.max.x + 1e-5f);
    EXPECT_GE(p.y, prim.bounds.min.y - 1e-5f);
    EXPECT_LE(p.y, prim.bounds.max.y + 1e-5f);
    EXPECT_GE(p.z, prim.bounds.min.z - 1e-5f);
    EXPECT_LE(p.z, prim.bounds.max.z + 1e-5f);
  }

  for (const Vec3f& n : prim.normals) {
    const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    EXPECT_THAT(len, FloatNear(1.0f, 1e-3f));
  }

  for (const std::uint32_t idx : prim.indices) {
    EXPECT_LT(idx, prim.positions.size());
  }

  for (std::size_t i = 0; i + 2u < prim.indices.size(); i += 3u) {
    const Vec3f& p0 = prim.positions[prim.indices[i]];
    const Vec3f& p1 = prim.positions[prim.indices[i + 1u]];
    const Vec3f& p2 = prim.positions[prim.indices[i + 2u]];
    const Vec3f e1 = {p1.x - p0.x, p1.y - p0.y, p1.z - p0.z};
    const Vec3f e2 = {p2.x - p0.x, p2.y - p0.y, p2.z - p0.z};
    const Vec3f face = {e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z,
                        e1.x * e2.y - e1.y * e2.x};
    const float faceLen = std::sqrt(face.x * face.x + face.y * face.y + face.z * face.z);
    if (faceLen > 1e-6f) {
      const Vec3f& n0 = prim.normals[prim.indices[i]];
      const float dot = face.x * n0.x + face.y * n0.y + face.z * n0.z;
      EXPECT_GT(dot, 0.0f) << "Triangle " << (i / 3u) << " winding disagrees with normal";
    }
  }
}

TEST(MeshBuilderTests, CubeHasExactBoundsAndOutwardNormals) {
  const GltfPrimitive cube = MeshBuilder::Cube({2.0f, 4.0f, 6.0f}, {0.2f, 0.4f, 0.6f, 1.0f});
  ExpectValidTrianglePrimitive(cube);
  EXPECT_THAT(cube.positions, SizeIs(24u));
  EXPECT_THAT(cube.indices, SizeIs(36u));
  EXPECT_THAT(cube.bounds.min.x, FloatNear(-1.0f, 1e-5f));
  EXPECT_THAT(cube.bounds.max.x, FloatNear(1.0f, 1e-5f));
  EXPECT_THAT(cube.bounds.min.y, FloatNear(-2.0f, 1e-5f));
  EXPECT_THAT(cube.bounds.max.y, FloatNear(2.0f, 1e-5f));
  EXPECT_THAT(cube.bounds.min.z, FloatNear(-3.0f, 1e-5f));
  EXPECT_THAT(cube.bounds.max.z, FloatNear(3.0f, 1e-5f));

  for (std::size_t i = 0; i < cube.positions.size(); ++i) {
    const float dot = cube.positions[i].x * cube.normals[i].x +
                      cube.positions[i].y * cube.normals[i].y +
                      cube.positions[i].z * cube.normals[i].z;
    EXPECT_THAT(dot, Gt(0.0f));
  }
}

TEST(MeshBuilderTests, RampFitsTileBoundsAndFacesOutward) {
  const GltfPrimitive ramp = MeshBuilder::Ramp({2.0f, 1.0f, 2.0f});
  ExpectValidTrianglePrimitive(ramp);
  EXPECT_THAT(ramp.bounds.min.x, FloatNear(-1.0f, 1e-5f));
  EXPECT_THAT(ramp.bounds.max.x, FloatNear(1.0f, 1e-5f));
  EXPECT_THAT(ramp.bounds.min.y, FloatNear(-0.5f, 1e-5f));
  EXPECT_THAT(ramp.bounds.max.y, FloatNear(0.5f, 1e-5f));
  EXPECT_THAT(ramp.bounds.min.z, FloatNear(-1.0f, 1e-5f));
  EXPECT_THAT(ramp.bounds.max.z, FloatNear(1.0f, 1e-5f));
}

TEST(MeshBuilderTests, RoundedBoxRespectsExtentAndBevel) {
  const GltfPrimitive box = MeshBuilder::RoundedBox({2.0f, 2.0f, 2.0f}, 0.25f, 3u);
  ExpectValidTrianglePrimitive(box);
  EXPECT_THAT(box.bounds.min.x, FloatNear(-1.0f, 1e-4f));
  EXPECT_THAT(box.bounds.max.x, FloatNear(1.0f, 1e-4f));
  EXPECT_THAT(box.bounds.min.y, FloatNear(-1.0f, 1e-4f));
  EXPECT_THAT(box.bounds.max.y, FloatNear(1.0f, 1e-4f));
  EXPECT_THAT(box.bounds.min.z, FloatNear(-1.0f, 1e-4f));
  EXPECT_THAT(box.bounds.max.z, FloatNear(1.0f, 1e-4f));

  const float maxCornerDistance = std::sqrt(3.0f);
  for (const Vec3f& p : box.positions) {
    const float dist = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
    EXPECT_THAT(dist, Le(maxCornerDistance - 0.1f));
  }
}

TEST(MeshBuilderTests, CylinderAndConeHaveExpectedDimensions) {
  const GltfPrimitive cyl = MeshBuilder::Cylinder(0.5f, 0.25f, 2.0f, 12u);
  ExpectValidTrianglePrimitive(cyl);
  EXPECT_THAT(cyl.bounds.min.y, FloatNear(-1.0f, 1e-4f));
  EXPECT_THAT(cyl.bounds.max.y, FloatNear(1.0f, 1e-4f));
  EXPECT_THAT(cyl.bounds.max.x, FloatNear(0.5f, 1e-2f));

  const GltfPrimitive cone = MeshBuilder::Cone(0.6f, 1.5f, 10u);
  ExpectValidTrianglePrimitive(cone);
  EXPECT_THAT(cone.bounds.min.y, FloatNear(-0.75f, 1e-4f));
  EXPECT_THAT(cone.bounds.max.y, FloatNear(0.75f, 1e-4f));
}

TEST(MeshBuilderTests, LowPolyRockIsDeterministicBySeed) {
  const GltfPrimitive rockA = MeshBuilder::LowPolyRock(1.0f, 42u, 1u);
  const GltfPrimitive rockB = MeshBuilder::LowPolyRock(1.0f, 42u, 1u);
  const GltfPrimitive rockC = MeshBuilder::LowPolyRock(1.0f, 99u, 1u);
  ExpectValidTrianglePrimitive(rockA);
  EXPECT_EQ(rockA.positions, rockB.positions);
  EXPECT_NE(rockA.positions, rockC.positions);
}

TEST(MeshBuilderTests, LowPolyTreeRestsOnGroundAndReachesHeight) {
  const GltfPrimitive tree = MeshBuilder::LowPolyTree(3.0f, 0.9f, 7u);
  ExpectValidTrianglePrimitive(tree);
  EXPECT_THAT(tree.bounds.min.y, FloatNear(0.0f, 1e-4f));
  EXPECT_THAT(tree.bounds.max.y, FloatNear(3.0f, 1e-4f));
}

TEST(MeshBuilderTests, ComputeSmoothNormalsProducesUnitVectors) {
  GltfPrimitive cube = MeshBuilder::Cube({1.0f, 1.0f, 1.0f});
  cube.normals.clear();
  MeshBuilder::ComputeSmoothNormals(cube);
  ExpectValidTrianglePrimitive(cube);
}

}  // namespace
}  // namespace donner::engine
