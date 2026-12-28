#include "donner/svg/renderer/PaintLoss.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <string_view>

namespace donner::svg {
namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();

Transform2d Matrix(double a, double b, double c, double d) {
  Transform2d result;
  result.data[0] = a;
  result.data[1] = b;
  result.data[2] = c;
  result.data[3] = d;
  return result;
}

TEST(PaintLoss, SingularTransformsHaveNoAreaAtAnyScale) {
  struct Case {
    std::string_view label;
    Transform2d transform;
    bool singular;
  };
  const Case cases[] = {
      {"identity", Transform2d(), false},
      {"small", Transform2d::Scale(1e-200), false},
      {"large", Transform2d::Scale(1e200), false},
      {"uneven", Transform2d::Scale(1e-200, 1e200), false},
      {"rotated and small", Transform2d::Rotate(0.4) * Transform2d::Scale(1e-9), false},
      {"infinite", Transform2d::Scale(kInfinity), false},
      {"zero", Transform2d::Scale(0.0), true},
      {"zero on one axis", Transform2d::Scale(1.0, 0.0), true},
      {"flat and rotated",
       Transform2d::Rotate(0.4) * Transform2d::Scale(1.0, 0.0) * Transform2d::Rotate(-0.7), true},
      {"parallel axes", Matrix(1.0, 2.0, 1e9, 2e9), true},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    EXPECT_THAT(IsSingular(c.transform), testing::Eq(c.singular));
  }
}

TEST(PaintLoss, VisibleAreaIsMeasuredInDevicePixels) {
  struct Case {
    std::string_view label;
    Box2d box;
    double scale;
    bool visible;
  };
  const Case cases[] = {
      {"ordinary", Box2d::FromXYWH(0.0, 0.0, 10.0, 10.0), 1.0, true},
      {"thin line", Box2d::FromXYWH(0.0, 0.0, 100.0, 0.01), 1.0, true},
      {"less than half a level", Box2d::FromXYWH(0.0, 0.0, 0.01, 0.01), 1.0, false},
      {"no area", Box2d::FromXYWH(0.0, 0.0, 100.0, 0.0), 1.0, false},
      {"small but magnified", Box2d::FromXYWH(0.0, 0.0, 1e-17, 1e-17), 1e18, true},
      {"large but reduced", Box2d::FromXYWH(0.0, 0.0, 100.0, 100.0), 1e-7, false},
      {"past double", Box2d::FromXYWH(0.0, 0.0, 1e200, 1e200), 1e200, true},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    EXPECT_THAT(IsVisibleOnSurface(c.box, Transform2d::Scale(c.scale), Vector2d(64.0, 64.0)),
                testing::Eq(c.visible));
  }
}

TEST(PaintLoss, OnlyThePartOnTheSurfaceIsVisible) {
  const Vector2d surface(64.0, 64.0);
  EXPECT_THAT(IsVisibleOnSurface(Box2d::FromXYWH(-10.0, 0.0, 9.0, 64.0), Transform2d(), surface),
              testing::IsFalse());
  EXPECT_THAT(IsVisibleOnSurface(Box2d::FromXYWH(64.0, 0.0, 9.0, 64.0), Transform2d(), surface),
              testing::IsFalse());
  EXPECT_THAT(IsVisibleOnSurface(Box2d::FromXYWH(-10.0, 0.0, 11.0, 64.0), Transform2d(), surface),
              testing::IsTrue());
  EXPECT_THAT(
      IsVisibleOnSurface(Box2d::FromXYWH(-1e300, -1e300, 2e300, 2e300), Transform2d(), surface),
      testing::IsTrue());
}

TEST(PaintLoss, EmptyPatternTilesAndFlatPatternsAreNotLost) {
  const Box2d tile = Box2d::FromXYWH(0.0, 0.0, 8.0, 8.0);
  EXPECT_THAT(PatternTileIsLost(tile, Transform2d::Scale(1e160)), testing::IsTrue());
  EXPECT_THAT(PatternTileIsLost(tile, Transform2d::Scale(kInfinity)), testing::IsTrue());
  EXPECT_THAT(PatternTileIsLost(Box2d::FromXYWH(0.0, 0.0, 1e-17, 1e-17), Transform2d()),
              testing::IsTrue());
  EXPECT_THAT(PatternTileIsLost(tile, Transform2d::Scale(0.0)), testing::IsFalse());
  EXPECT_THAT(PatternTileIsLost(Box2d::FromXYWH(0.0, 0.0, 0.0, 8.0), Transform2d::Scale(1e160)),
              testing::IsFalse());
}

}  // namespace
}  // namespace donner::svg
