#include "tools/mcp-servers/editor-control/EditorControlReferenceRegion.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <numbers>
#include <optional>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::editor::mcp {
namespace {

using ::testing::Eq;
using ::testing::IsFalse;
using ::testing::IsTrue;
using ::testing::Optional;

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

PixelRect Pixels(int x, int y, int width, int height) {
  return PixelRect{.origin = Vector2i(x, y), .size = Vector2i(width, height)};
}

TEST(EditorControlReferenceRegionTest, AcceptsFiniteNonEmptyRects) {
  EXPECT_THAT(IsUsableDocumentRect(Box2d::FromXYWH(-20.0, 5.0, 0.5, 300.0)), IsTrue());
  EXPECT_THAT(IsUsableDocumentRect(Box2d::FromXYWH(0.0, 0.0, 1e9, 1e9)), IsTrue());
}

TEST(EditorControlReferenceRegionTest, RejectsNonFiniteEmptyAndOversizedRects) {
  for (const Box2d& rect : {
           Box2d::FromXYWH(kNaN, 0.0, 10.0, 10.0),
           Box2d::FromXYWH(0.0, kInfinity, 10.0, 10.0),
           Box2d::FromXYWH(0.0, 0.0, kInfinity, 10.0),
           Box2d::FromXYWH(0.0, 0.0, 10.0, kNaN),
           Box2d::FromXYWH(0.0, 0.0, 0.0, 10.0),
           Box2d::FromXYWH(0.0, 0.0, 10.0, -1.0),
           Box2d::FromXYWH(0.0, 0.0, 2e9, 10.0),
           Box2d::FromXYWH(-2e9, 0.0, 10.0, 10.0),
       }) {
    EXPECT_THAT(IsUsableDocumentRect(rect), IsFalse()) << rect;
    EXPECT_THAT(RasterFromDocumentRect(rect, Vector2i(10, 10)), Eq(std::nullopt)) << rect;
  }
}

TEST(EditorControlReferenceRegionTest, MapsRectWithOffsetAndUnequalScale) {
  const std::optional<Transform2d> rasterFromDocument =
      RasterFromDocumentRect(Box2d::FromXYWH(20.0, 10.0, 40.0, 40.0), Vector2i(80, 20));
  ASSERT_THAT(rasterFromDocument.has_value(), IsTrue());
  EXPECT_THAT(rasterFromDocument->transformPosition(Vector2d(20.0, 10.0)), Vector2Near(0.0, 0.0));
  EXPECT_THAT(rasterFromDocument->transformPosition(Vector2d(60.0, 50.0)), Vector2Near(80.0, 20.0));
  EXPECT_THAT(rasterFromDocument->transformPosition(Vector2d(30.0, 20.0)), Vector2Near(20.0, 5.0));
}

TEST(EditorControlReferenceRegionTest, RejectsRasterSizesAndScalesOutOfRange) {
  const Box2d rect = Box2d::FromXYWH(0.0, 0.0, 10.0, 10.0);
  EXPECT_THAT(RasterFromDocumentRect(rect, Vector2i(0, 10)), Eq(std::nullopt));
  EXPECT_THAT(RasterFromDocumentRect(rect, Vector2i(10, -1)), Eq(std::nullopt));
  EXPECT_THAT(RasterFromDocumentRect(Box2d::FromXYWH(0.0, 0.0, 1e-7, 10.0), Vector2i(10, 10)),
              Eq(std::nullopt));
  EXPECT_THAT(RasterFromDocumentRect(Box2d::FromXYWH(0.0, 0.0, 10.0, 1e8), Vector2i(10, 10)),
              Eq(std::nullopt));
}

TEST(EditorControlReferenceRegionTest, RejectsRotationSkewAndSingularTransforms) {
  EXPECT_THAT(
      IsScaleAndTranslation(Transform2d::Scale(2.0, 0.5) * Transform2d::Translate(3.0, 4.0)),
      IsTrue());
  EXPECT_THAT(IsScaleAndTranslation(Transform2d::Rotate(std::numbers::pi / 2.0)), IsFalse());
  EXPECT_THAT(IsScaleAndTranslation(Transform2d::SkewX(0.1)), IsFalse());
  EXPECT_THAT(IsScaleAndTranslation(Transform2d::Scale(0.0, 1.0)), IsFalse());
  EXPECT_THAT(IsScaleAndTranslation(Transform2d::Scale(kNaN, 1.0)), IsFalse());
}

TEST(EditorControlReferenceRegionTest, WidensRegionToWholePixels) {
  const Transform2d rasterFromDocument = Transform2d::Scale(2.0, 1.0);
  EXPECT_THAT(PixelsCoveringRegion(Box2d::FromXYWH(1.25, 1.25, 2.0, 2.0), rasterFromDocument,
                                   Vector2i(20, 20)),
              Optional(Pixels(2, 1, 5, 3)));
}

/// 0.07 * 100 is slightly more than 7, which must not add an eighth pixel.
TEST(EditorControlReferenceRegionTest, RegionEndingOnPixelEdgeAddsNoPixel) {
  EXPECT_THAT(PixelsCoveringRegion(Box2d::FromXYWH(0.0, 0.0, 0.07, 0.07), Transform2d::Scale(100.0),
                                   Vector2i(20, 20)),
              Optional(Pixels(0, 0, 7, 7)));
}

TEST(EditorControlReferenceRegionTest, ClipsRegionToRaster) {
  const Vector2i rasterSize(20, 10);
  EXPECT_THAT(
      PixelsCoveringRegion(Box2d::FromXYWH(-5.0, -5.0, 8.0, 8.0), Transform2d(), rasterSize),
      Optional(Pixels(0, 0, 3, 3)));
  EXPECT_THAT(PixelsCoveringRegion(Box2d::FromXYWH(18.0, 8.0, 1e9, 1e9), Transform2d(), rasterSize),
              Optional(Pixels(18, 8, 2, 2)));
  EXPECT_THAT(PixelsCoveringRegion(Box2d::FromXYWH(20.0, 0.0, 5.0, 5.0), Transform2d(), rasterSize),
              Eq(std::nullopt));
  EXPECT_THAT(PixelsCoveringRegion(Box2d::FromXYWH(-9.0, 0.0, 5.0, 5.0), Transform2d(), rasterSize),
              Eq(std::nullopt));
}

/// A 100x100 viewBox centered in a 200x100 canvas starts at raster x = 50.
TEST(EditorControlReferenceRegionTest, ReportsLetterboxedPixelsInDocumentSpace) {
  const Transform2d rasterFromDocument = Transform2d::Translate(50.0, 0.0);
  EXPECT_THAT(DocumentBoundsOfPixels(Pixels(48, 0, 16, 16), rasterFromDocument),
              BoxEq(Vector2Near(-2.0, 0.0), Vector2Near(14.0, 16.0)));
}

TEST(EditorControlReferenceRegionTest, PixelBoundsRoundTripThroughUnequalScale) {
  const std::optional<Transform2d> rasterFromDocument =
      RasterFromDocumentRect(Box2d::FromXYWH(-7.0, 13.0, 30.0, 70.0), Vector2i(90, 35));
  ASSERT_THAT(rasterFromDocument.has_value(), IsTrue());
  const PixelRect pixels = Pixels(9, 4, 31, 17);
  EXPECT_THAT(PixelsCoveringRegion(DocumentBoundsOfPixels(pixels, *rasterFromDocument),
                                   *rasterFromDocument, Vector2i(90, 35)),
              Optional(pixels));
}

}  // namespace
}  // namespace donner::editor::mcp
