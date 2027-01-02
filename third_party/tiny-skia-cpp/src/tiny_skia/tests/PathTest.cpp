#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "tiny_skia/Path.h"
#include "tiny_skia/PathBuilder.h"
#include "tiny_skia/Stroke.h"
#include "tiny_skia/Stroker.h"

using ::testing::Optional;

// ---- computeTightBounds tests ----

TEST(PathTest, ComputeTightBoundsOnEmptyPathReturnsNullopt) {
  tiny_skia::Path path;
  EXPECT_EQ(path.computeTightBounds(), std::nullopt);
}

TEST(PathTest, ComputeTightBoundsOnLinePathMatchesBounds) {
  tiny_skia::PathBuilder builder;
  builder.moveTo(10.0f, 20.0f);
  builder.lineTo(30.0f, 40.0f);
  auto path = builder.finish();
  ASSERT_TRUE(path.has_value());

  auto tight = path->computeTightBounds();
  ASSERT_THAT(tight, Optional(testing::_));
  EXPECT_FLOAT_EQ(tight->left(), 10.0f);
  EXPECT_FLOAT_EQ(tight->top(), 20.0f);
  EXPECT_FLOAT_EQ(tight->right(), 30.0f);
  EXPECT_FLOAT_EQ(tight->bottom(), 40.0f);

  // For line-only paths, tight bounds == control point bounds.
  auto normal = path->bounds();
  EXPECT_FLOAT_EQ(tight->left(), normal.left());
  EXPECT_FLOAT_EQ(tight->top(), normal.top());
  EXPECT_FLOAT_EQ(tight->right(), normal.right());
  EXPECT_FLOAT_EQ(tight->bottom(), normal.bottom());
}

TEST(PathTest, ComputeTightBoundsOnQuadPathTighterThanBounds) {
  // A quadratic curve whose control point extends above the curve.
  // Move(0,0), Quad(50,100, 100,0): control point at (50,100) but
  // the curve never reaches y=100.
  tiny_skia::PathBuilder builder;
  builder.moveTo(0.0f, 0.0f);
  builder.quadTo(50.0f, 100.0f, 100.0f, 0.0f);
  auto path = builder.finish();
  ASSERT_TRUE(path.has_value());

  auto tight = path->computeTightBounds();
  ASSERT_THAT(tight, Optional(testing::_));
  // The curve's maximum y is 50 (at t=0.5), not 100.
  EXPECT_LT(tight->bottom(), 100.0f);
  EXPECT_NEAR(tight->bottom(), 50.0f, 0.01f);

  // Regular bounds include the control point.
  auto normal = path->bounds();
  EXPECT_FLOAT_EQ(normal.bottom(), 100.0f);
}

TEST(PathTest, ComputeTightBoundsOnCubicPathTighterThanBounds) {
  // Cubic with control points that overshoot.
  // Move(0,0), Cubic(0,100, 100,100, 100,0) — a symmetric arch.
  tiny_skia::PathBuilder builder;
  builder.moveTo(0.0f, 0.0f);
  builder.cubicTo(0.0f, 100.0f, 100.0f, 100.0f, 100.0f, 0.0f);
  auto path = builder.finish();
  ASSERT_TRUE(path.has_value());

  auto tight = path->computeTightBounds();
  ASSERT_THAT(tight, Optional(testing::_));
  // Max y of the curve is 75 (at t=0.5 for this symmetric cubic).
  EXPECT_LT(tight->bottom(), 100.0f);
  EXPECT_NEAR(tight->bottom(), 75.0f, 0.01f);

  // Regular bounds include control points at y=100.
  auto normal = path->bounds();
  EXPECT_FLOAT_EQ(normal.bottom(), 100.0f);
}

// ---- clear tests ----

TEST(PathTest, ClearReturnsEmptyPathBuilder) {
  tiny_skia::PathBuilder builder;
  builder.moveTo(10.0f, 20.0f);
  builder.lineTo(30.0f, 40.0f);
  auto path = builder.finish();
  ASSERT_TRUE(path.has_value());
  ASSERT_FALSE(path->empty());

  auto newBuilder = path->clear();
  EXPECT_TRUE(path->empty());       // Path should be empty after clear.
  EXPECT_TRUE(newBuilder.empty());  // Builder starts empty.

  // The returned builder should be usable.
  newBuilder.moveTo(1.0f, 2.0f);
  newBuilder.lineTo(3.0f, 4.0f);
  auto newPath = newBuilder.finish();
  ASSERT_TRUE(newPath.has_value());
  EXPECT_EQ(newPath->size(), 2u);
}

// ---- StrokeDash validation tests (ported from Rust dash.rs: test) ----

TEST(PathTest, StrokeDashCreateRejectsInvalidDashArrays) {
  // Empty array.
  EXPECT_FALSE(tiny_skia::StrokeDash::create({}, 0.0f).has_value());
  // Odd number of entries.
  EXPECT_FALSE(tiny_skia::StrokeDash::create({1.0f}, 0.0f).has_value());
  // Odd number of entries (3).
  EXPECT_FALSE(tiny_skia::StrokeDash::create({1.0f, 2.0f, 3.0f}, 0.0f).has_value());
  // Negative value in array.
  EXPECT_FALSE(tiny_skia::StrokeDash::create({1.0f, -2.0f}, 0.0f).has_value());
  // All zeros.
  EXPECT_FALSE(tiny_skia::StrokeDash::create({0.0f, 0.0f}, 0.0f).has_value());
  // Sum is zero (1 + -1 = 0).
  EXPECT_FALSE(tiny_skia::StrokeDash::create({1.0f, -1.0f}, 0.0f).has_value());
  // Infinite offset.
  EXPECT_FALSE(tiny_skia::StrokeDash::create({1.0f, 1.0f}, std::numeric_limits<float>::infinity())
                   .has_value());
  // Infinite value in array.
  EXPECT_FALSE(tiny_skia::StrokeDash::create({1.0f, std::numeric_limits<float>::infinity()}, 0.0f)
                   .has_value());
}

// Ported from Rust dash.rs: bug_26
TEST(PathTest, StrokeDashBug26DashingRegressionProducesValidPath) {
  tiny_skia::PathBuilder pb;
  pb.moveTo(665.54f, 287.3f);
  pb.lineTo(675.67f, 273.04f);
  pb.lineTo(675.52f, 271.32f);
  pb.lineTo(674.79f, 269.61f);
  pb.lineTo(674.05f, 268.04f);
  pb.lineTo(672.88f, 266.47f);
  pb.lineTo(671.27f, 264.9f);
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  auto strokeDash = tiny_skia::StrokeDash::create({6.0f, 4.5f}, 0.0f);
  ASSERT_TRUE(strokeDash.has_value());

  auto dashed = path->dash(*strokeDash, 1.0f);
  EXPECT_TRUE(dashed.has_value()) << "dashing a polyline with a valid dash should succeed";
}

// Each dash has the direction of the path where the dash starts, also if the dash has no length.
TEST(PathTest, DashReturnsTheDirectionOfEachDash) {
  using tiny_skia::Point;
  const auto directions = [](const tiny_skia::PathBuilder& builder, std::vector<float> dashes,
                             float offset = 0.0f) {
    tiny_skia::PathBuilder copy = builder;
    const auto path = copy.finish();
    const auto dash = tiny_skia::StrokeDash::create(std::move(dashes), offset);
    EXPECT_THAT(path, Optional(::testing::_));
    EXPECT_THAT(dash, Optional(::testing::_));
    std::vector<Point> result;
    if (path.has_value() && dash.has_value()) {
      (void)path->dash(*dash, 1.0f, nullptr, &result);
    }
    return result;
  };
  const auto isDirection = [](float x, float y) {
    return ::testing::AllOf(::testing::Field(&Point::x, ::testing::FloatNear(x, 1e-3f)),
                            ::testing::Field(&Point::y, ::testing::FloatNear(y, 1e-3f)));
  };
  const auto slope = isDirection(0.6f, 0.8f);
  const auto right = isDirection(1.0f, 0.0f);
  const auto down = isDirection(0.0f, 1.0f);
  const auto left = isDirection(-1.0f, 0.0f);
  const auto up = isDirection(0.0f, -1.0f);

  tiny_skia::PathBuilder line;
  line.moveTo(0.0f, 0.0f);
  line.lineTo(36.0f, 48.0f);
  EXPECT_THAT(directions(line, {0.0f, 20.0f}), ::testing::ElementsAre(slope, slope, slope));
  EXPECT_THAT(directions(line, {5.0f, 30.0f}), ::testing::ElementsAre(slope, slope));

  // A dash on a corner has the direction of the segment that starts there.
  tiny_skia::PathBuilder corner;
  corner.moveTo(0.0f, 0.0f);
  corner.lineTo(40.0f, 0.0f);
  corner.lineTo(40.0f, 30.0f);
  EXPECT_THAT(directions(corner, {0.0f, 20.0f}), ::testing::ElementsAre(right, right, down, down));

  tiny_skia::PathBuilder quad;
  quad.moveTo(0.0f, 0.0f);
  quad.quadTo(36.0f, 48.0f, 72.0f, 0.0f);
  EXPECT_THAT(directions(quad, {0.0f, 1000.0f}), ::testing::ElementsAre(slope));

  tiny_skia::PathBuilder cubic;
  cubic.moveTo(0.0f, 0.0f);
  cubic.cubicTo(0.0f, 0.0f, 36.0f, 48.0f, 72.0f, 0.0f);
  EXPECT_THAT(directions(cubic, {0.0f, 1000.0f}), ::testing::ElementsAre(slope))
      << "a cubic that starts with its control point";

  // The last dash of a closed contour goes on after the start, and is one contour.
  tiny_skia::PathBuilder square;
  square.moveTo(0.0f, 0.0f);
  square.lineTo(10.0f, 0.0f);
  square.lineTo(10.0f, 10.0f);
  square.lineTo(0.0f, 10.0f);
  square.close();
  EXPECT_THAT(directions(square, {20.0f, 5.0f}, 15.0f), ::testing::ElementsAre(down, up));
  EXPECT_THAT(directions(square, {0.0f, 25.0f}), ::testing::ElementsAre(left, right));
}

// A contour without a length takes the direction of the contour before it, or else of the one after
// it, also if that contour has no dash.
TEST(PathTest, DashedPointsTakeTheDirectionOfANeighbor) {
  using tiny_skia::Point;
  tiny_skia::PathBuilder builder;
  builder.moveTo(5.0f, 5.0f);
  builder.close();
  builder.moveTo(0.0f, 0.0f);
  builder.lineTo(0.0f, 10.0f);
  builder.lineTo(10.0f, 10.0f);
  builder.moveTo(5.0f, 5.0f);
  builder.lineTo(5.0f, 5.0f);
  const auto path = builder.finish();
  const auto dash = tiny_skia::StrokeDash::create({0.0f, 1000.0f}, 0.0f);
  ASSERT_THAT(path, Optional(::testing::_));
  ASSERT_THAT(dash, Optional(::testing::_));
  std::vector<Point> directions;
  EXPECT_THAT(path->dash(*dash, 1.0f, nullptr, &directions), Optional(::testing::_));
  EXPECT_THAT(directions,
              ::testing::ElementsAre(Point::fromXY(0.0f, 1.0f), Point::fromXY(0.0f, 1.0f),
                                     Point::fromXY(1.0f, 0.0f)));

  tiny_skia::PathBuilder onlyPoint;
  onlyPoint.moveTo(5.0f, 5.0f);
  onlyPoint.close();
  const auto point = onlyPoint.finish();
  ASSERT_THAT(point, Optional(::testing::_));
  directions.clear();
  EXPECT_THAT(point->dash(*dash, 1.0f, nullptr, &directions), Optional(::testing::_));
  EXPECT_THAT(directions, ::testing::ElementsAre(Point::zero()));
}

// ---- Stroker tests (ported from Rust stroker.rs) ----

namespace {

// Helper to assert a PathSegment is a MoveTo with the given coordinates.
void expectMoveTo(const std::optional<tiny_skia::PathSegment>& seg, float x, float y,
                  const char* context) {
  ASSERT_TRUE(seg.has_value()) << context << ": expected MoveTo but got end of segments";
  EXPECT_EQ(seg->kind, tiny_skia::PathSegment::Kind::MoveTo) << context;
  EXPECT_NEAR(seg->pts[0].x, x, 1e-4f) << context << " x";
  EXPECT_NEAR(seg->pts[0].y, y, 1e-4f) << context << " y";
}

// Helper to assert a PathSegment is a LineTo with the given coordinates.
void expectLineTo(const std::optional<tiny_skia::PathSegment>& seg, float x, float y,
                  const char* context) {
  ASSERT_TRUE(seg.has_value()) << context << ": expected LineTo but got end of segments";
  EXPECT_EQ(seg->kind, tiny_skia::PathSegment::Kind::LineTo) << context;
  EXPECT_NEAR(seg->pts[0].x, x, 1e-4f) << context << " x";
  EXPECT_NEAR(seg->pts[0].y, y, 1e-4f) << context << " y";
}

// Helper to assert a PathSegment is a Close.
void expectClose(const std::optional<tiny_skia::PathSegment>& seg, const char* context) {
  ASSERT_TRUE(seg.has_value()) << context << ": expected Close but got end of segments";
  EXPECT_EQ(seg->kind, tiny_skia::PathSegment::Kind::Close) << context;
}

}  // namespace

// Ported from Rust stroker.rs: auto_close
// Exact segment-level verification of stroking a closed triangle with auto_close.
// This mirrors the Rust test which checks every segment's coordinates in order.
TEST(PathTest, StrokerAutoCloseTriangleProducesExpectedSegments) {
  // A triangle.
  tiny_skia::PathBuilder pb;
  pb.moveTo(10.0f, 10.0f);
  pb.lineTo(20.0f, 50.0f);
  pb.lineTo(30.0f, 10.0f);
  pb.close();
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  tiny_skia::Stroke stroke;
  auto strokePath = tiny_skia::PathStroker().stroke(*path, stroke, 1.0f);
  ASSERT_TRUE(strokePath.has_value()) << "stroking a triangle must succeed";

  tiny_skia::PathSegmentsIter iter(*strokePath);
  iter.setAutoClose(true);

  // Outer sub-path (Rust exact values from stroker.rs auto_close test).
  expectMoveTo(iter.next(), 10.485071f, 9.878732f, "outer[0] MoveTo");
  expectLineTo(iter.next(), 20.485071f, 49.878731f, "outer[1] LineTo");
  expectLineTo(iter.next(), 20.0f, 50.0f, "outer[2] LineTo");
  expectLineTo(iter.next(), 19.514929f, 49.878731f, "outer[3] LineTo");
  expectLineTo(iter.next(), 29.514929f, 9.878732f, "outer[4] LineTo");
  expectLineTo(iter.next(), 30.0f, 10.0f, "outer[5] LineTo");
  expectLineTo(iter.next(), 30.0f, 10.5f, "outer[6] LineTo");
  expectLineTo(iter.next(), 10.0f, 10.5f, "outer[7] LineTo");
  expectLineTo(iter.next(), 10.0f, 10.0f, "outer[8] LineTo");
  expectLineTo(iter.next(), 10.485071f, 9.878732f, "outer[9] LineTo (auto-close)");
  expectClose(iter.next(), "outer[10] Close");

  // Inner sub-path.
  expectMoveTo(iter.next(), 9.3596115f, 9.5f, "inner[0] MoveTo");
  expectLineTo(iter.next(), 30.640388f, 9.5f, "inner[1] LineTo");
  expectLineTo(iter.next(), 20.485071f, 50.121269f, "inner[2] LineTo");
  expectLineTo(iter.next(), 19.514929f, 50.121269f, "inner[3] LineTo");
  expectLineTo(iter.next(), 9.514929f, 10.121268f, "inner[4] LineTo");
  expectLineTo(iter.next(), 9.3596115f, 9.5f, "inner[5] LineTo (auto-close)");
  expectClose(iter.next(), "inner[6] Close");

  // No more segments.
  EXPECT_FALSE(iter.next().has_value()) << "should have no more segments after both sub-paths";
}

// Ported from Rust stroker.rs: cubic_1
// From skia/tests/StrokeTest.cpp — degenerate cubic (all four points identical)
// should produce no stroke output.
TEST(PathTest, StrokerDegenerateCubicProducesNoStroke) {
  tiny_skia::PathBuilder pb;
  pb.moveTo(51.0161362f, 1511.52478f);
  pb.cubicTo(51.0161362f, 1511.52478f, 51.0161362f, 1511.52478f, 51.0161362f, 1511.52478f);
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  tiny_skia::Stroke stroke;
  stroke.width = 0.394537568f;

  auto result = tiny_skia::PathStroker().stroke(*path, stroke, 1.0f);
  EXPECT_FALSE(result.has_value())
      << "stroking a degenerate cubic (all points identical) should return nullopt";
}

// Ported from Rust stroker.rs: cubic_2
// From skia/tests/StrokeTest.cpp — near-degenerate cubic with slightly different
// control points should produce a valid stroke.
TEST(PathTest, StrokerNearDegenerateCubicProducesStroke) {
  tiny_skia::PathBuilder pb;
  pb.moveTo(std::bit_cast<float>(std::uint32_t{0x424c1086}),
            std::bit_cast<float>(std::uint32_t{0x44bcf0cb}));
  pb.cubicTo(std::bit_cast<float>(std::uint32_t{0x424c107c}),
             std::bit_cast<float>(std::uint32_t{0x44bcf0cb}),
             std::bit_cast<float>(std::uint32_t{0x424c10c2}),
             std::bit_cast<float>(std::uint32_t{0x44bcf0cb}),
             std::bit_cast<float>(std::uint32_t{0x424c1119}),
             std::bit_cast<float>(std::uint32_t{0x44bcf0ca}));
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  tiny_skia::Stroke stroke;
  stroke.width = 0.394537568f;

  auto result = tiny_skia::PathStroker().stroke(*path, stroke, 1.0f);
  EXPECT_TRUE(result.has_value())
      << "stroking a near-degenerate cubic with slightly different points should succeed";
}

// Ported from Rust stroker.rs: big
// From skia/tests/StrokeTest.cpp (skbug.com/6491)
// Large stroke width can cause numerical instabilities.
TEST(PathTest, StrokerBigStrokeWidthDoesNotCrash) {
  tiny_skia::PathBuilder pb;
  pb.moveTo(std::bit_cast<float>(std::uint32_t{0x46380000}),
            std::bit_cast<float>(std::uint32_t{0xc6380000}));  // 11776, -11776
  pb.lineTo(std::bit_cast<float>(std::uint32_t{0x46a00000}),
            std::bit_cast<float>(std::uint32_t{0xc6a00000}));  // 20480, -20480
  pb.lineTo(std::bit_cast<float>(std::uint32_t{0x468c0000}),
            std::bit_cast<float>(std::uint32_t{0xc68c0000}));  // 17920, -17920
  pb.lineTo(std::bit_cast<float>(std::uint32_t{0x46100000}),
            std::bit_cast<float>(std::uint32_t{0xc6100000}));  // 9216, -9216
  pb.lineTo(std::bit_cast<float>(std::uint32_t{0x46380000}),
            std::bit_cast<float>(std::uint32_t{0xc6380000}));  // 11776, -11776
  pb.close();
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  tiny_skia::Stroke stroke;
  stroke.width = 1.49679073e+10f;

  auto result = tiny_skia::PathStroker().stroke(*path, stroke, 1.0f);
  EXPECT_TRUE(result.has_value()) << "very large stroke width should still produce a valid path";
}

// Ported from Rust stroker.rs: quad_stroker_one_off
// From skia/tests/StrokerTest.cpp
TEST(PathTest, StrokerQuadStrokerOneOff) {
  tiny_skia::PathBuilder pb;
  pb.moveTo(std::bit_cast<float>(std::uint32_t{0x43c99223}),
            std::bit_cast<float>(std::uint32_t{0x42b7417e}));
  pb.quadTo(std::bit_cast<float>(std::uint32_t{0x4285d839}),
            std::bit_cast<float>(std::uint32_t{0x43ed6645}),
            std::bit_cast<float>(std::uint32_t{0x43c941c8}),
            std::bit_cast<float>(std::uint32_t{0x42b3ace3}));
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  tiny_skia::Stroke stroke;
  stroke.width = 164.683548f;

  auto result = tiny_skia::PathStroker().stroke(*path, stroke, 1.0f);
  EXPECT_TRUE(result.has_value())
      << "quad stroker one-off test from Skia should produce a valid path";
}

// Ported from Rust stroker.rs: cubic_stroker_one_off
// From skia/tests/StrokerTest.cpp
TEST(PathTest, StrokerCubicStrokerOneOff) {
  tiny_skia::PathBuilder pb;
  pb.moveTo(std::bit_cast<float>(std::uint32_t{0x433f5370}),
            std::bit_cast<float>(std::uint32_t{0x43d1f4b3}));
  pb.cubicTo(std::bit_cast<float>(std::uint32_t{0x4331cb76}),
             std::bit_cast<float>(std::uint32_t{0x43ea3340}),
             std::bit_cast<float>(std::uint32_t{0x4388f498}),
             std::bit_cast<float>(std::uint32_t{0x42f7f08d}),
             std::bit_cast<float>(std::uint32_t{0x43f1cd32}),
             std::bit_cast<float>(std::uint32_t{0x42802ec1}));
  auto path = pb.finish();
  ASSERT_TRUE(path.has_value());

  tiny_skia::Stroke stroke;
  stroke.width = 42.835968f;

  auto result = tiny_skia::PathStroker().stroke(*path, stroke, 1.0f);
  EXPECT_TRUE(result.has_value())
      << "cubic stroker one-off test from Skia should produce a valid path";
}
