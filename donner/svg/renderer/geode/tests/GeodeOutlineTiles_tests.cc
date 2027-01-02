#include "donner/svg/renderer/geode/GeodeOutlineTiles.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/base/Path.h"

namespace donner::geode {
namespace {

using testing::AllOf;
using testing::Eq;
using testing::Ge;
using testing::IsEmpty;
using testing::IsFalse;
using testing::IsTrue;
using testing::Le;
using testing::Lt;
using testing::SizeIs;

constexpr double kTolerance = 0.1;

/// Dashes of a line: \p count rects 0.25 wide and 8 high, 0.5 apart.
Path Dashes(int count) {
  PathBuilder builder;
  for (int i = 0; i < count; ++i) {
    const double x = 0.5 * i;
    builder.addRect(Box2d({x, 0.0}, {x + 0.25, 8.0}));
  }
  return builder.build();
}

TEST(GeodeOutlineTiles, TilesCoverTheVisiblePartOnce) {
  // At two pixels per unit, the dashes cover 1024 by 16 pixels. The target shows 600 by 10 of them.
  const Path outline = Dashes(1024);
  const Transform2d deviceFromOutline = Transform2d::Scale(2.0);
  const GeodePathEncoder::Limits limits{.maximumCurvesPerBand = 256u};
  ASSERT_THAT(GeodePathEncoder::encode(outline, FillRule::NonZero, kTolerance, limits).rejected(),
              IsTrue())
      << "Premise: one encode does not hold the outline";

  const OutlineTiles result =
      DivideOutline(outline, deviceFromOutline, Vector2d(600.0, 10.0), kTolerance, limits);

  EXPECT_THAT(result.complete, IsTrue());
  EXPECT_THAT(result.encodes, Ge(result.tiles.size()));
  EXPECT_THAT(result.tiles, SizeIs(AllOf(Ge(4u), Le(16u))));
  double end = 0.0;
  for (const OutlineTile& tile : result.tiles) {
    EXPECT_THAT(tile.pixels.topLeft, Eq(Vector2d(end, 0.0))) << "Tiles lie side by side";
    EXPECT_THAT(tile.pixels.bottomRight.y, Eq(10.0));
    EXPECT_THAT(tile.encoded.outcome, Eq(EncodedPath::Outcome::Ready));
    const Box2d held = deviceFromOutline.transformBox(tile.outline.bounds());
    EXPECT_THAT(held.topLeft.x, Le(tile.pixels.topLeft.x));
    EXPECT_THAT(held.bottomRight.x, Ge(tile.pixels.bottomRight.x - 0.5))
        << "A gap of half a pixel can be at the end";
    EXPECT_THAT(held.width(), Lt(tile.pixels.width() + 4.0))
        << "Dashes of other tiles are left out";
    end = tile.pixels.bottomRight.x;
  }
  EXPECT_THAT(end, Eq(600.0));
}

TEST(GeodeOutlineTiles, GivesUpWhenASmallTileHasTooManyCurves) {
  // All of these rects cover the same pixel, so no tile has fewer of them.
  PathBuilder builder;
  for (int i = 0; i < 100; ++i) {
    builder.addRect(Box2d({0.005 * i, 0.0}, {0.005 * i + 0.5, 64.0}));
  }
  const OutlineTiles result = DivideOutline(builder.build(), Transform2d(), Vector2d(64.0, 64.0),
                                            kTolerance, {.maximumCurvesPerBand = 32u});

  EXPECT_THAT(result.complete, IsFalse());
  EXPECT_THAT(result.tiles, IsEmpty());
  EXPECT_THAT(result.encodes, Le(3u)) << "The first tile with a side of 16 pixels ends the search";
  EXPECT_THAT(result.rejectedPoints, Ge(100u * 4u));
}

TEST(GeodeOutlineTiles, EncodesNothingOutOfView) {
  const OutlineTiles result =
      DivideOutline(Dashes(1024), Transform2d::Translate(Vector2d(0.0, 100.0)),
                    Vector2d(64.0, 64.0), kTolerance, {.maximumCurvesPerBand = 32u});

  EXPECT_THAT(result.complete, IsTrue());
  EXPECT_THAT(result.tiles, IsEmpty());
  EXPECT_THAT(result.encodes, Eq(0u));
}

TEST(GeodeOutlineTiles, RetainedBytesCoversTileOutlinesAndEncodes) {
  const OutlineTiles empty;
  EXPECT_THAT(empty.retainedBytes(), testing::Optional(Eq(0u)));

  const OutlineTiles result =
      DivideOutline(Dashes(1024), Transform2d::Scale(2.0), Vector2d(600.0, 10.0), kTolerance,
                    {.maximumCurvesPerBand = 256u});
  ASSERT_THAT(result.complete, IsTrue());
  ASSERT_THAT(result.tiles, testing::Not(IsEmpty()));
  std::size_t expected = result.tiles.capacity() * sizeof(OutlineTile);
  for (const OutlineTile& tile : result.tiles) {
    const std::optional<std::size_t> pathBytes = tile.outline.retainedBytes();
    ASSERT_THAT(pathBytes, testing::Optional(testing::Gt(0u)));
    EXPECT_THAT(tile.retainedBytes(),
                testing::Optional(Eq(*pathBytes + tile.encoded.retainedBytes())));
    expected += *pathBytes + tile.encoded.retainedBytes();
  }
  EXPECT_THAT(result.retainedBytes(), testing::Optional(Eq(expected)));
}

}  // namespace
}  // namespace donner::geode
