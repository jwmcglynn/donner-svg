#include "donner/svg/text/VisualTextLength.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <vector>

#include "donner/svg/core/LengthAdjust.h"

namespace donner::svg {
namespace {

using testing::AllOf;
using testing::DoubleNear;
using testing::ElementsAre;
using testing::Field;
using testing::Optional;

constexpr double kTolerance = 1e-9;

/// Matches a cell by its smaller and larger edge.
auto Edges(double start, double end) {
  return AllOf(Field("start", &VisualLengthCell::start, DoubleNear(start, kTolerance)),
               Field("length", &VisualLengthCell::length, DoubleNear(end - start, kTolerance)));
}

/// Cells of length 10 that follow one another from 0.
std::vector<VisualLengthCell> AdjacentCells(size_t count) {
  std::vector<VisualLengthCell> cells;
  for (size_t index = 0; index < count; ++index) {
    cells.push_back({.start = 10.0 * static_cast<double>(index), .length = 10.0});
  }
  return cells;
}

/// Adjusts text under a work limit that no test reaches.
class VisualTextLengthTest : public testing::Test {
protected:
  VisualTextLength lengths(const std::vector<VisualLengthCell>& cells) {
    return VisualTextLength(cells, work_);
  }

  size_t work_ = 10000;
};

TEST_F(VisualTextLengthTest, SpacingAlsoFollowsTheLastCharacter) {
  VisualTextLength text = lengths(AdjacentCells(4));
  ASSERT_TRUE(text.adjust(std::vector<size_t>{1, 2}, 40, LengthAdjust::Spacing));
  EXPECT_THAT(text.extent(std::vector<size_t>{1, 2}), Optional(DoubleNear(40, kTolerance)));
  EXPECT_THAT(text.place(), ElementsAre(Edges(0, 10), Edges(10, 20), Edges(40, 50), Edges(70, 80)));
}

TEST_F(VisualTextLengthTest, ScalingStretchesCharactersAndTheGapsBetweenThem) {
  VisualTextLength text = lengths({{.start = 0, .length = 10}, {.start = 12, .length = 10}});
  ASSERT_TRUE(text.adjust(std::vector<size_t>{0, 1}, 44, LengthAdjust::SpacingAndGlyphs));
  const auto cells = text.place();
  EXPECT_THAT(cells, ElementsAre(Edges(0, 20), Edges(24, 44)));
  EXPECT_THAT(cells, testing::Each(Field("scale", &VisualLengthCell::scale, DoubleNear(2, 1e-9))));
}

/// Hit tests extend a character over the distance after it, and need to know where it comes from.
TEST_F(VisualTextLengthTest, CellsReportHowTheDistanceBeforeThemChanged) {
  const auto gap = [](double scale, double added) {
    return AllOf(Field("gapScale", &VisualLengthCell::gapScale, DoubleNear(scale, kTolerance)),
                 Field("addedGap", &VisualLengthCell::addedGap, DoubleNear(added, kTolerance)));
  };
  const std::vector<VisualLengthCell> cells = {
      {.start = 0, .length = 10}, {.start = 12, .length = 10}, {.start = 24, .length = 10}};
  VisualTextLength spaced = lengths(cells);
  ASSERT_TRUE(spaced.adjust(std::vector<size_t>{0, 1}, 40, LengthAdjust::Spacing));
  EXPECT_THAT(spaced.place(), ElementsAre(gap(1, 0), gap(1, 18), gap(1, 18)));

  VisualTextLength scaled = lengths(cells);
  ASSERT_TRUE(scaled.adjust(std::vector<size_t>{0, 1}, 44, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(scaled.place(), ElementsAre(gap(1, 0), gap(2, 0), gap(1, 0)));
}

TEST_F(VisualTextLengthTest, OneCharacterHasNoSpacing) {
  VisualTextLength text = lengths(AdjacentCells(2));
  ASSERT_TRUE(text.adjust(std::vector<size_t>{0}, 30, LengthAdjust::Spacing));
  EXPECT_THAT(text.place(), ElementsAre(Edges(0, 10), Edges(10, 20)));
}

TEST_F(VisualTextLengthTest, IslandsReachTheLengthAroundOtherText) {
  const std::vector<size_t> members = {0, 1, 3};
  VisualTextLength spaced = lengths(AdjacentCells(4));
  ASSERT_TRUE(spaced.adjust(members, 60, LengthAdjust::Spacing));
  EXPECT_THAT(spaced.place(),
              ElementsAre(Edges(0, 10), Edges(20, 30), Edges(40, 50), Edges(50, 60)));

  VisualTextLength scaled = lengths(AdjacentCells(4));
  ASSERT_TRUE(scaled.adjust(members, 60, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(scaled.place(), ElementsAre(Edges(0, 50.0 / 3), Edges(50.0 / 3, 100.0 / 3),
                                          Edges(100.0 / 3, 130.0 / 3), Edges(130.0 / 3, 60)));
}

TEST_F(VisualTextLengthTest, ScalingKeepsTheGapsAroundOtherText) {
  // The second and third character belong to another element, which has letter spacing.
  VisualTextLength text = lengths({{.start = 0, .length = 10},
                                   {.start = 10, .length = 10},
                                   {.start = 25, .length = 10},
                                   {.start = 40, .length = 10}});
  const std::vector<size_t> members = {0, 3};
  ASSERT_TRUE(text.adjust(members, 90, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(text.extent(members), Optional(DoubleNear(90, kTolerance)));
  EXPECT_THAT(text.place(), ElementsAre(Edges(0, 30), Edges(30, 40), Edges(45, 55), Edges(60, 90)));
}

TEST_F(VisualTextLengthTest, ParentKeepsTheCharactersOfAnInterleavedChild) {
  for (const LengthAdjust mode : {LengthAdjust::Spacing, LengthAdjust::SpacingAndGlyphs}) {
    SCOPED_TRACE(mode);
    VisualTextLength text = lengths(AdjacentCells(4));
    ASSERT_TRUE(text.adjust(std::vector<size_t>{0, 1, 3}, 60, LengthAdjust::SpacingAndGlyphs));
    ASSERT_TRUE(text.adjust(std::vector<size_t>{0, 1, 2, 3}, 100, mode));
    // Only the parent's own character, the third, can change its size.
    const double thirdStart = mode == LengthAdjust::Spacing ? 160.0 / 3 : 100.0 / 3;
    const double thirdEnd = mode == LengthAdjust::Spacing ? 190.0 / 3 : 250.0 / 3;
    EXPECT_THAT(text.place(), ElementsAre(Edges(0, 50.0 / 3), Edges(50.0 / 3, 100.0 / 3),
                                          Edges(thirdStart, thirdEnd), Edges(250.0 / 3, 100)));
  }
}

TEST_F(VisualTextLengthTest, ParentScalesAroundAChildThatMovesBackward) {
  // The second character of the child starts 30 to the left of where the first one ends.
  VisualTextLength text = lengths({{.start = -20, .length = 10, .absolute = true},
                                   {.start = -10, .length = 10},
                                   {.start = -30, .length = 10},
                                   {.start = -20, .length = 10},
                                   {.start = -10, .length = 10}});
  const std::vector<size_t> child = {1, 2, 3};
  const std::vector<size_t> parent = {0, 1, 2, 3, 4};
  ASSERT_TRUE(text.adjust(child, 60, LengthAdjust::Spacing));
  // The last character moves by the missing 30, which also moves the leftmost one.
  EXPECT_THAT(text.extent(child), Optional(DoubleNear(35, kTolerance)));
  ASSERT_TRUE(text.adjust(parent, 100, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(text.extent(parent), Optional(DoubleNear(100, kTolerance)));
  EXPECT_THAT(text.place(), ElementsAre(Edges(-20, 7.5), Edges(7.5, 17.5), Edges(2.5, 12.5),
                                        Edges(27.5, 37.5), Edges(52.5, 80)));
}

TEST_F(VisualTextLengthTest, ScaleFollowsAChangeOfTheOutermostCharacter) {
  // At first the rigid second character holds the right edge, and a larger first character only
  // moves the left edge. Later the first character holds the right edge too.
  VisualTextLength text = lengths({{.start = 0, .length = 10}, {.start = -5, .length = 20}});
  ASSERT_TRUE(text.adjust(std::vector<size_t>{1}, 20, LengthAdjust::Spacing));
  ASSERT_TRUE(text.adjust(std::vector<size_t>{0, 1}, 60, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(text.place(), ElementsAre(Edges(0, 40), Edges(-20, 0)));
}

TEST_F(VisualTextLengthTest, AbsolutePositionStaysInPlace) {
  VisualTextLength text = lengths({{.start = 0, .length = 10},
                                   {.start = 10, .length = 10},
                                   {.start = 15, .length = 10, .absolute = true},
                                   {.start = 25, .length = 10}});
  ASSERT_TRUE(text.adjust(std::vector<size_t>{0, 1}, 50, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(text.place(), ElementsAre(Edges(0, 25), Edges(25, 50), Edges(15, 25), Edges(25, 35)));
}

TEST_F(VisualTextLengthTest, UnreachableLengthsKeepFiniteCells) {
  VisualTextLength small = lengths(AdjacentCells(3));
  ASSERT_TRUE(small.adjust(std::vector<size_t>{1}, 10, LengthAdjust::Spacing));
  ASSERT_TRUE(small.adjust(std::vector<size_t>{0, 1, 2}, 5, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(small.place(), ElementsAre(Edges(0, 0), Edges(0, 10), Edges(10, 10)));

  VisualTextLength large = lengths(AdjacentCells(2));
  ASSERT_TRUE(large.adjust(std::vector<size_t>{0, 1}, 1e300, LengthAdjust::SpacingAndGlyphs));
  EXPECT_THAT(large.place(), ElementsAre(Edges(0, 10), Edges(10, 20)));
}

TEST_F(VisualTextLengthTest, WorkLimitStopsTheAdjustment) {
  const std::vector<size_t> members = {0, 1, 2, 3};
  work_ = 6;
  VisualTextLength text = lengths(AdjacentCells(4));
  EXPECT_THAT(text.extent(members), Optional(DoubleNear(40, kTolerance)));
  EXPECT_FALSE(text.adjust(members, 80, LengthAdjust::Spacing));
  EXPECT_THAT(work_, testing::Eq(0u));
}

}  // namespace
}  // namespace donner::svg
