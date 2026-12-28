/// @file
/// Tests for the estimate of a stroke's dash work.

#include "donner/svg/renderer/DashWork.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <utility>
#include <vector>

using testing::Eq;
using testing::Optional;

namespace donner::svg {
namespace {

/// A horizontal line of \p length.
Path Line(double length) {
  return PathBuilder().moveTo({0, 0}).lineTo({length, 0}).build();
}

/// Dash work of \p path with \p dashes, in the units of the path.
std::optional<std::size_t> Estimate(const Path& path, std::vector<double> dashes,
                                    double pathLength = 0.0) {
  StrokeStyle style;
  style.dashArray = std::move(dashes);
  style.pathLength = pathLength;
  return EstimateDashWorkUnits(path, style);
}

TEST(DashWork, CountsDashesAndOneMorePattern) {
  EXPECT_THAT(Estimate(Line(10), {1, 1}), Optional(Eq(5u + 1u)));
  EXPECT_THAT(Estimate(Line(10), {1, 3}), Optional(Eq(3u + 1u))) << "rounded up";
  EXPECT_THAT(Estimate(Line(10), {1, 1, 2, 1}), Optional(Eq(4u + 2u))) << "two dashes a pattern";
  EXPECT_THAT(Estimate(Line(10), {2}), Optional(Eq(3u + 1u))) << "an odd pattern is repeated";
}

TEST(DashWork, CountsEveryContour) {
  const Path square = PathBuilder().addRect(Box2d({0, 0}, {10, 10})).build();
  EXPECT_THAT(Estimate(square, {5, 5}), Optional(Eq(4u + 1u))) << "with the closing line";
  const Path lines =
      PathBuilder().moveTo({0, 0}).lineTo({10, 0}).moveTo({0, 5}).lineTo({10, 5}).build();
  EXPECT_THAT(Estimate(lines, {1, 1}), Optional(Eq(2u * (5u + 1u))));
  const Path point = PathBuilder().moveTo({3, 3}).lineTo({3, 3}).build();
  EXPECT_THAT(Estimate(point, {1, 1}), Optional(Eq(0u))) << "a contour without a length";
}

TEST(DashWork, MeasuresCurvesByTheirControlPolygon) {
  const Path quad = PathBuilder().moveTo({0, 0}).quadTo({10, 0}, {10, 10}).build();
  EXPECT_THAT(Estimate(quad, {1, 1}), Optional(Eq(10u + 1u)));
  const Path cubic = PathBuilder().moveTo({0, 0}).curveTo({10, 0}, {10, 10}, {0, 10}).build();
  EXPECT_THAT(Estimate(cubic, {1, 1}), Optional(Eq(15u + 1u)));
}

TEST(DashWork, ScalesDashesByThePathLength) {
  EXPECT_THAT(Estimate(Line(100), {1, 1}, /*pathLength=*/10), Optional(Eq(5u + 1u)));
  const Path lines =
      PathBuilder().moveTo({0, 0}).lineTo({75, 0}).moveTo({0, 5}).lineTo({25, 5}).build();
  EXPECT_THAT(Estimate(lines, {1, 1}, /*pathLength=*/16), Optional(Eq((6u + 1u) + (2u + 1u))))
      << "all contours share the length";
}

TEST(DashWork, StrokeWithoutDashesTakesNone) {
  EXPECT_THAT(Estimate(Line(10), {}), Optional(Eq(0u)));
  EXPECT_THAT(Estimate(Line(10), {1, -1}), Optional(Eq(0u)));
  EXPECT_THAT(Estimate(Line(10), {0, 0}), Optional(Eq(0u)));
  EXPECT_THAT(Estimate(Line(10), std::vector<double>(StrokeStyle::kMaxDashEntries + 1, 1.0)),
              Optional(Eq(0u)))
      << "strokeToFill draws such a stroke solid";
}

TEST(DashWork, StopsCountingAboveTheMaximum) {
  constexpr double kDashes = kMaximumDashWorkUnits - 1;
  EXPECT_THAT(Estimate(Line(2 * kDashes), {1, 1}), Optional(Eq(kMaximumDashWorkUnits)));
  EXPECT_THAT(Estimate(Line(2 * kDashes + 1), {1, 1}), Optional(Eq(kMaximumDashWorkUnits + 1)));
  EXPECT_THAT(Estimate(Line(1e30), {1, 1}), Optional(Eq(kMaximumDashWorkUnits + 1)));
  const Path lines =
      PathBuilder().moveTo({0, 0}).lineTo({1e30, 0}).moveTo({0, 5}).lineTo({10, 5}).build();
  EXPECT_THAT(Estimate(lines, {1, 1}), Optional(Eq(kMaximumDashWorkUnits + 1)));
}

TEST(DashWork, HasNoEstimateForALengthThatIsNotFinite) {
  const Path line = PathBuilder().moveTo({-1e308, 0}).lineTo({1e308, 0}).build();
  EXPECT_THAT(Estimate(line, {1, 1}), Eq(std::nullopt));
}

}  // namespace
}  // namespace donner::svg
