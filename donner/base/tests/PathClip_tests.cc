#include "donner/base/PathClip.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner {
namespace {

using ::testing::IsFalse;
using ::testing::IsTrue;
using ::testing::Le;

const Box2d kRect(Vector2d(10, 20), Vector2d(50, 60));

/// Whether both paths fill the same points of \ref kRect, and \p clipped fills no point around it.
void ExpectFillsOnlyRect(const Path& clipped, const Path& original) {
  for (const FillRule rule : {FillRule::NonZero, FillRule::EvenOdd}) {
    SCOPED_TRACE(rule == FillRule::NonZero ? "nonzero" : "evenodd");
    // The offsets keep the samples away from the borders and from lines at whole numbers.
    for (double y = -30.37; y < 110.0; y += 1.7) {
      for (double x = -30.71; x < 110.0; x += 1.9) {
        const Vector2d point(x, y);
        // With a tolerance, points near the curve count as inside, and how near depends on how the
        // curve is split.
        const bool expected =
            kRect.contains(point) && original.isInside(point, rule, /*boundaryTolerance=*/0.0);
        ASSERT_THAT(clipped.isInside(point, rule, /*boundaryTolerance=*/0.0), testing::Eq(expected))
            << point;
      }
    }
  }
  const Box2d bounds = clipped.bounds();
  EXPECT_THAT(bounds.topLeft.x, testing::Ge(kRect.topLeft.x - 1e-9));
  EXPECT_THAT(bounds.topLeft.y, testing::Ge(kRect.topLeft.y - 1e-9));
  EXPECT_THAT(bounds.bottomRight.x, Le(kRect.bottomRight.x + 1e-9));
  EXPECT_THAT(bounds.bottomRight.y, Le(kRect.bottomRight.y + 1e-9));
}

TEST(PathClipTest, PathInsideIsUnchanged) {
  const Path path = PathBuilder().addCircle({30, 40}, 20).build();
  EXPECT_THAT(ClipPathToRect(path, kRect), testing::Eq(path));
}

TEST(PathClipTest, PathOutsideLeavesNothing) {
  EXPECT_THAT(ClipPathToRect(PathBuilder().addCircle({80, 40}, 20).build(), kRect).empty(),
              IsTrue());
  EXPECT_THAT(ClipPathToRect(Path(), kRect).empty(), IsTrue());
}

TEST(PathClipTest, LargerRectBecomesTheRect) {
  const Path path = PathBuilder().addRect(Box2d(Vector2d(-5, -5), Vector2d(90, 90))).build();
  EXPECT_THAT(ClipPathToRect(path, kRect).bounds(), testing::Eq(kRect));
  ExpectFillsOnlyRect(ClipPathToRect(path, kRect), path);
}

TEST(PathClipTest, LinesThatLeaveAndReturn) {
  const Path star = PathBuilder()
                        .moveTo({30, 0})
                        .lineTo({48, 75})
                        .lineTo({-5, 28})
                        .lineTo({65, 28})
                        .lineTo({12, 75})
                        .closePath()
                        .build();
  ExpectFillsOnlyRect(ClipPathToRect(star, kRect), star);
}

TEST(PathClipTest, CurvesThatCrossAnEdgeTwice) {
  // The curves bulge out of the rectangle, but all their ends are inside.
  const Path quadratic =
      PathBuilder().moveTo({15, 30}).quadTo({30, -20}, {45, 30}).quadTo({80, 40}, {45, 50}).build();
  ExpectFillsOnlyRect(ClipPathToRect(quadratic, kRect), quadratic);

  const Path cubic = PathBuilder()
                         .moveTo({15, 40})
                         .curveTo({15, -30}, {45, 100}, {45, 30})
                         .curveTo({90, 90}, {-30, 90}, {15, 40})
                         .closePath()
                         .build();
  ExpectFillsOnlyRect(ClipPathToRect(cubic, kRect), cubic);
  EXPECT_THAT(std::ranges::any_of(
                  ClipPathToRect(cubic, kRect).commands(),
                  [](const Path::Command& command) { return command.verb == Path::Verb::CurveTo; }),
              IsTrue())
      << "Curves stay curves";
}

/// Turn a point around the center of \ref kRect, which is a square, by quarter turns.
Vector2d QuarterTurns(Vector2d point, int turns) {
  const Vector2d center = (kRect.topLeft + kRect.bottomRight) * 0.5;
  for (int i = 0; i < turns; ++i) {
    const Vector2d offset = point - center;
    point = center + Vector2d(-offset.y, offset.x);
  }
  return point;
}

TEST(PathClipTest, CurvesThatStartOrEndOnAnEdge) {
  // The curves leave the rectangle at its lower edge.
  const std::vector<std::vector<Vector2d>> curves = {
      {{20, 60}, {30, 70}, {45, 90}},            // Quadratic that stays outside.
      {{20, 60}, {32, 90}, {44, 60}},            // Quadratic that ends on the edge as well.
      {{20, 60}, {25, 70}, {35, 75}, {45, 90}},  // The same two as cubics.
      {{20, 60}, {25, 90}, {40, 90}, {44, 60}},
  };
  for (std::size_t curve = 0; curve < curves.size(); ++curve) {
    for (int turns = 0; turns < 4; ++turns) {
      for (const bool reversed : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << "curve " << curve << ", turns " << turns << ", reversed " << reversed);
        std::vector<Vector2d> points = curves[curve];
        points.push_back({44, 30});
        points.push_back({20, 30});
        if (reversed) {
          // The contour starts at the other end of the curve.
          std::reverse(points.begin(), points.end() - 2);
          std::swap(points[points.size() - 2], points.back());
        }
        for (Vector2d& point : points) {
          point = QuarterTurns(point, turns);
        }
        PathBuilder builder;
        builder.moveTo(points[0]);
        if (points.size() == 5) {
          builder.quadTo(points[1], points[2]);
        } else {
          builder.curveTo(points[1], points[2], points[3]);
        }
        const Path path =
            builder.lineTo(points[points.size() - 2]).lineTo(points.back()).closePath().build();
        ExpectFillsOnlyRect(ClipPathToRect(path, kRect), path);
      }
    }
  }
}

TEST(PathClipTest, KeepsWindingOfNestedContours) {
  // The inner contours turn against and with the outer one, so only the first one is a hole with
  // the nonzero rule.
  const Path path = PathBuilder()
                        .addRect(Box2d(Vector2d(0, 0), Vector2d(100, 100)))
                        .moveTo({0, 30})
                        .lineTo({0, 40})
                        .lineTo({30, 40})
                        .lineTo({30, 30})
                        .closePath()
                        .addRect(Box2d(Vector2d(35, 45), Vector2d(70, 80)))
                        .build();
  ExpectFillsOnlyRect(ClipPathToRect(path, kRect), path);
}

TEST(PathClipTest, ClosesOpenSubpathsLikeFilling) {
  const Path open = PathBuilder().moveTo({0, 0}).lineTo({100, 50}).lineTo({0, 100}).build();
  const Path closed =
      PathBuilder().moveTo({0, 0}).lineTo({100, 50}).lineTo({0, 100}).closePath().build();
  ExpectFillsOnlyRect(ClipPathToRect(open, kRect), closed);
}

TEST(PathClipTest, EmptyAndInvertedRectsFillNothing) {
  const Path path = PathBuilder().addCircle({30, 40}, 30).build();
  for (const Box2d& rect :
       {Box2d(Vector2d(30, 40), Vector2d(30, 60)), Box2d(Vector2d(50, 60), Vector2d(10, 20))}) {
    SCOPED_TRACE(rect);
    const Path clipped = ClipPathToRect(path, rect);
    EXPECT_THAT(clipped.isInside({30.5, 45.5}), IsFalse());
    EXPECT_THAT(clipped.isInside({25.5, 35.5}), IsFalse());
  }
}

TEST(PathClipTest, SizeGrowsLinearly) {
  PathBuilder builder;
  constexpr int kTeeth = 5000;
  for (int i = 0; i < kTeeth; ++i) {
    const double x = 15.0 + 30.0 * i / kTeeth;
    builder.moveTo({x, 40}).curveTo({x, -90}, {x + 5, 170}, {x + 2, 40}).closePath();
  }
  const Path path = builder.build();
  EXPECT_THAT(ClipPathToRect(path, kRect).verbCount(), Le(path.verbCount() * 6));
}

TEST(PathClipTest, NonFinitePointsEnd) {
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
  for (const double value : {kInfinity, -kInfinity, kNaN}) {
    const Path path = PathBuilder()
                          .moveTo({20, 30})
                          .curveTo({value, 0}, {30, value}, {40, 40})
                          .lineTo({value, value})
                          .closePath()
                          .build();
    EXPECT_THAT(ClipPathToRect(path, kRect).verbCount(), Le(path.verbCount() * 6));
  }
}

}  // namespace
}  // namespace donner
