/// @file
/// Tests for the estimate of a stroke's dash work.

#include "donner/svg/renderer/DashWork.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

using testing::AllOf;
using testing::DoubleNear;
using testing::ElementsAreArray;
using testing::Eq;
using testing::Field;
using testing::IsEmpty;
using testing::Optional;
using testing::SizeIs;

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

/// \ref ReplaceFineDashes for \p dashes on a stroke of \p width.
DrawnDashes Replace(const std::vector<double>& dashes UTILS_LIFETIME_BOUND, double width = 1.0,
                    StrokeLinecap cap = StrokeLinecap::Butt,
                    const Transform2d& deviceFromStroke = Transform2d()) {
  return ReplaceFineDashes(dashes, /*dashOffset=*/0.0, width, cap, StrokeCorners(),
                           deviceFromStroke);
}

/// Matches dashes that are replaced by \p coverage.
auto IsReplacedBy(double coverage) {
  return AllOf(Field("lengths", &DrawnDashes::lengths, IsEmpty()),
               Field("coverage", &DrawnDashes::coverage, DoubleNear(coverage, 1e-9)));
}

/// Matches the unchanged \p dashes.
auto Keeps(const std::vector<double>& dashes) {
  return AllOf(Field("lengths", &DrawnDashes::lengths, ElementsAreArray(dashes)),
               Field("coverage", &DrawnDashes::coverage, Eq(1.0)));
}

TEST(ReplaceFineDashes, GivesTheShareOfTheDashes) {
  EXPECT_THAT(Replace({1e-4, 1e-6}), IsReplacedBy(100.0 / 101.0));
  EXPECT_THAT(Replace({3e-3, 1e-3}), IsReplacedBy(0.75));
  EXPECT_THAT(Replace({3e-3, 2e-3, 0.0, 1e-3}), IsReplacedBy(0.5));
  EXPECT_THAT(Replace({0.0, 1e-3}), IsReplacedBy(0.0));
  EXPECT_THAT(Replace({1e-3, 0.0}), IsReplacedBy(1.0));
}

TEST(ReplaceFineDashes, RepeatsAnOddNumberOfLengths) {
  EXPECT_THAT(Replace({1e-3}), IsReplacedBy(0.5));
  EXPECT_THAT(Replace({3e-3, 1e-3, 2e-3}), IsReplacedBy(0.5));
}

TEST(ReplaceFineDashes, GivesTheGapAtTheStartOfASolidStroke) {
  const auto gapAtStart = [](const std::vector<double>& dashes, double dashOffset) {
    return ReplaceFineDashes(dashes, dashOffset, 1.0, StrokeLinecap::Butt, StrokeCorners(),
                             Transform2d())
        .gapAtStart;
  };
  EXPECT_THAT(gapAtStart({1e-3, 3e-3}, 5e-4), Eq(std::nullopt));
  EXPECT_THAT(gapAtStart({1e-3, 3e-3}, 2e-3), Optional(DoubleNear(2e-3, 1e-12)));
  EXPECT_THAT(gapAtStart({1.0, 3.0}, 2.0), Eq(std::nullopt)) << "keeps its dashes";
}

TEST(ReplaceFineDashes, KeepsDashesThatCanBeSeen) {
  const std::vector<double> dashes = {0.1, 0.03};
  EXPECT_THAT(Replace(dashes), Keeps(dashes));
  EXPECT_THAT(Replace({0.1, 0.025}), IsReplacedBy(0.8)) << "exactly the longest pattern";
}

TEST(ReplaceFineDashes, KeepsWhatIsNotADashPattern) {
  for (const std::vector<double>& dashes : {
           std::vector<double>{},
           std::vector<double>{0.0, 0.0},
           std::vector<double>{1e-3, -1e-4},
       }) {
    EXPECT_THAT(Replace(dashes), Keeps(dashes)) << testing::PrintToString(dashes);
  }
  EXPECT_THAT(Replace({1e-3, std::numeric_limits<double>::quiet_NaN()}).lengths, SizeIs(2));
}

TEST(ReplaceFineDashes, MeasuresTheLongestDirectionOnTheDevice) {
  const std::vector<double> dashes = {0.5, 0.5};
  EXPECT_THAT(Replace(dashes, 1.0, StrokeLinecap::Butt, Transform2d::Scale(0.125)),
              IsReplacedBy(0.5));
  EXPECT_THAT(Replace(dashes, 1.0, StrokeLinecap::Butt, Transform2d::Scale({0.01, 0.126})),
              Keeps(dashes));
  EXPECT_THAT(Replace(dashes, 1.0, StrokeLinecap::Butt,
                      Transform2d::Scale({0.01, 0.12}) * Transform2d::Rotate(0.7)),
              IsReplacedBy(0.5));
  EXPECT_THAT(Replace(dashes, 1.0, StrokeLinecap::Butt,
                      Transform2d::Scale({0.01, 0.13}) * Transform2d::Rotate(0.7)),
              Keeps(dashes));
}

TEST(ReplaceFineDashes, SquareCapsCoverAPartOfTheGaps) {
  EXPECT_THAT(Replace({0.0, 0.1}, 0.04, StrokeLinecap::Square), IsReplacedBy(0.4));
  EXPECT_THAT(Replace({0.0, 0.1}, 0.2, StrokeLinecap::Square), IsReplacedBy(1.0));
}

/// The covered share is the area of the round dots, or of the parts of them that do not overlap,
/// divided by the area of the stroke.
TEST(ReplaceFineDashes, RoundCapsCoverAPartOfTheGaps) {
  constexpr double kPi = MathConstants<double>::kPi;
  EXPECT_THAT(Replace({0.0, 0.1}, 0.1, StrokeLinecap::Round), IsReplacedBy(kPi / 4.0))
      << "dots that touch";
  EXPECT_THAT(Replace({0.0, 0.1}, 0.05, StrokeLinecap::Round), IsReplacedBy(kPi / 8.0))
      << "dots apart";
  // Two circles of radius 1 with the centers 1 apart: each strip between them is covered up to the
  // height sqrt(3) / 2 in full.
  EXPECT_THAT(Replace({0.0, 0.05}, 0.1, StrokeLinecap::Round),
              IsReplacedBy(kPi / 6.0 + std::sqrt(3.0) / 4.0))
      << "dots that overlap";
  EXPECT_THAT(Replace({0.0, 1e-6}, 1.0, StrokeLinecap::Round), IsReplacedBy(1.0));
}

/// The caps next to a corner decide how it looks. A miter tip stays under round caps if a dash lies
/// on the corner more often than not. Square caps fill a right angle, whose miter ratio is the
/// square root of 2.
TEST(ReplaceFineDashes, CapsShapeTheCorners) {
  struct CornerCase {
    std::string_view label;
    std::vector<double> dashes;
    StrokeLinecap cap;
    StrokeCorners corners;
    StrokeLinejoin join;
    testing::Matcher<double> miterLimit;
  };
  const auto justOverARightAngle = AllOf(testing::Gt(std::sqrt(2.0)), testing::Lt(1.45));
  using enum StrokeLinejoin;
  const std::vector<CornerCase> cases = {
      {"butt", {1e-3, 1e-3}, StrokeLinecap::Butt, {Miter, 3.0}, Miter, Eq(3.0)},
      {"butt_bevel", {0.0, 1e-3}, StrokeLinecap::Butt, {Bevel, 3.0}, Bevel, Eq(3.0)},
      {"round_dots", {0.0, 1e-3}, StrokeLinecap::Round, {Miter, 3.0}, Round, Eq(3.0)},
      {"round_half", {1e-3}, StrokeLinecap::Round, {Miter, 3.0}, Round, Eq(3.0)},
      {"round_long_dashes", {3e-3, 1e-3}, StrokeLinecap::Round, {Miter, 3.0}, Miter, Eq(3.0)},
      {"round_bevel", {3e-3, 1e-3}, StrokeLinecap::Round, {Bevel, 3.0}, Round, Eq(3.0)},
      {"square", {1e-3, 1e-3}, StrokeLinecap::Square, {Miter, 3.0}, Miter, Eq(3.0)},
      {"square_low_limit",
       {1e-3, 1e-3},
       StrokeLinecap::Square,
       {Miter, 1.0},
       Miter,
       justOverARightAngle},
      {"square_round",
       {3e-3, 1e-3},
       StrokeLinecap::Square,
       {Round, 3.0},
       Miter,
       justOverARightAngle},
      {"dashes_that_can_be_seen", {1.0, 1.0}, StrokeLinecap::Round, {Bevel, 3.0}, Bevel, Eq(3.0)},
  };
  for (const CornerCase& cornerCase : cases) {
    SCOPED_TRACE(cornerCase.label);
    const DrawnDashes drawn = ReplaceFineDashes(cornerCase.dashes, 0.0, 10.0, cornerCase.cap,
                                                cornerCase.corners, Transform2d());
    EXPECT_THAT(drawn.corners.join, Eq(cornerCase.join));
    EXPECT_THAT(drawn.corners.miterLimit, cornerCase.miterLimit);
  }
}

}  // namespace
}  // namespace donner::svg
