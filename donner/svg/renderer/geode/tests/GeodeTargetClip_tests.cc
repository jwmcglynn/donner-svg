#include "donner/svg/renderer/geode/GeodeTargetClip.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <ostream>
#include <string_view>

#include "donner/base/MathUtils.h"

namespace donner::geode {

/// Prints an outcome by name in a test failure.
void PrintTo(TargetClip::Outcome outcome, std::ostream* os) {
  switch (outcome) {
    case TargetClip::Outcome::Unchanged: *os << "Unchanged"; break;
    case TargetClip::Outcome::Clipped: *os << "Clipped"; break;
    case TargetClip::Outcome::Lost: *os << "Lost"; break;
  }
}

namespace {

using testing::AllOf;
using testing::Eq;
using testing::Ge;
using testing::Le;

const Vector2d kTargetSize(64.0, 48.0);

Box2d Square(double extent) {
  return Box2d(Vector2d(-extent, -extent), Vector2d(extent, extent));
}

TEST(GeodeTargetClip, KeepsABoxThatIsNearOrDrawsNothing) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  struct Case {
    std::string_view label;
    Box2d box;
    Transform2d targetFromLocal;
  };
  const Case cases[] = {
      {"small", Box2d({1.0, 2.0}, {30.0, 40.0}), Transform2d()},
      {"a million pixels", Square(1e6), Transform2d()},
      {"small after the transform", Square(1e12), Transform2d::Scale(1e-9)},
      {"outside", Box2d({100.0, 0.0}, {1e30, 1e30}), Transform2d()},
      {"without a width", Box2d({5.0, -1e30}, {5.0, 1e30}), Transform2d()},
      {"flat transform", Square(1e30), Transform2d::Scale(1.0, 0.0)},
      {"not a number", Box2d({nan, -1e30}, {1e30, 1e30}), Transform2d()},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    EXPECT_THAT(ClipBoxNearTarget(c.box, c.targetFromLocal, kTargetSize).outcome,
                Eq(TargetClip::Outcome::Unchanged));
  }
}

TEST(GeodeTargetClip, ClipsAHugeBoxAroundTheTarget) {
  for (const double extent : {1e7, 1e9, 1e12, 1e30, 1e37}) {
    SCOPED_TRACE(testing::Message() << "extent=" << extent);
    const TargetClip clip = ClipBoxNearTarget(Square(extent), Transform2d(), kTargetSize);
    ASSERT_THAT(clip.outcome, Eq(TargetClip::Outcome::Clipped));
    EXPECT_THAT(clip.box.topLeft.x, AllOf(Ge(-3.0), Le(-2.0)));
    EXPECT_THAT(clip.box.topLeft.y, AllOf(Ge(-3.0), Le(-2.0)));
    EXPECT_THAT(clip.box.bottomRight.x, AllOf(Ge(66.0), Le(67.0)));
    EXPECT_THAT(clip.box.bottomRight.y, AllOf(Ge(50.0), Le(51.0)));
  }
}

TEST(GeodeTargetClip, DoesNotMoveAnEdgeInTheTarget) {
  const TargetClip clip =
      ClipBoxNearTarget(Box2d({-1e12, 10.25}, {20.5, 1e12}), Transform2d(), kTargetSize);
  ASSERT_THAT(clip.outcome, Eq(TargetClip::Outcome::Clipped));
  EXPECT_THAT(clip.box.topLeft.y, Eq(10.25));
  EXPECT_THAT(clip.box.bottomRight.x, Eq(20.5));
}

TEST(GeodeTargetClip, CoversTheTargetUnderAnyTransform) {
  const Transform2d transforms[] = {
      Transform2d::Scale(1e12),
      Transform2d::Scale(-1e-3, 1e5),
      Transform2d::Rotate(MathConstants<double>::kPi / 5.0) * Transform2d::Translate(30.0, -7.0),
      Transform2d::SkewX(0.7) * Transform2d::Scale(1e6, 3.0),
  };
  const Vector2d targetCorners[] = {Vector2d(0.0, 0.0), Vector2d(64.0, 0.0), Vector2d(64.0, 48.0),
                                    Vector2d(0.0, 48.0)};
  for (const Transform2d& targetFromLocal : transforms) {
    SCOPED_TRACE(testing::Message() << targetFromLocal);
    const TargetClip clip = ClipBoxNearTarget(Square(1e15), targetFromLocal, kTargetSize);
    ASSERT_THAT(clip.outcome, Eq(TargetClip::Outcome::Clipped));
    const Transform2d localFromTarget = targetFromLocal.inverse();
    for (const Vector2d& corner : targetCorners) {
      const Vector2d local = localFromTarget.transformPosition(corner);
      EXPECT_THAT(local.x, AllOf(Ge(clip.box.topLeft.x), Le(clip.box.bottomRight.x)));
      EXPECT_THAT(local.y, AllOf(Ge(clip.box.topLeft.y), Le(clip.box.bottomRight.y)));
    }
  }
}

// Single precision cannot tell the pixels of the target apart from so far away.
TEST(GeodeTargetClip, ReportsABoxWithADistantOriginAsLost) {
  const Transform2d targetFromLocal = Transform2d::Translate(1e13, 0.0);
  const Box2d box({-2e13, -1e13}, {0.0, 1e13});
  EXPECT_THAT(ClipBoxNearTarget(box, targetFromLocal, kTargetSize).outcome,
              Eq(TargetClip::Outcome::Lost));
}

}  // namespace
}  // namespace donner::geode
