#include "donner/svg/renderer/PaintLoss.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <initializer_list>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/MathUtils.h"
#include "donner/base/Path.h"
#include "donner/css/Color.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/renderer/RendererInterface.h"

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

TEST(PaintLoss, ABoxWithoutAKnownPlaceCanReachTheSurface) {
  struct Case {
    std::string_view label;
    Box2d box;
    Transform2d deviceFromBox;
    bool reaches;
  };
  const auto rotated = [](double degrees, double scale, const Vector2d& corner) {
    return Transform2d::Scale(scale) *
           Transform2d::Rotate(degrees * MathConstants<double>::kDegToRad) *
           Transform2d::Translate(corner);
  };
  const Box2d huge = Box2d::FromXYWH(0.0, 0.0, 1e300, 1e300);
  const Box2d ordinary = Box2d::FromXYWH(0.0, 0.0, 10.0, 10.0);
  const Case cases[] = {
      {"on the surface", ordinary, Transform2d(), true},
      {"outside", ordinary, Transform2d::Translate(100.0, 0.0), false},
      {"huge and outside", huge, Transform2d::Translate(100.0, 0.0), false},
      {"rotated by 30 degrees", huge, rotated(30.0, 1e10, {32.0, -100.0}), true},
      {"rotated by 45 degrees", huge, rotated(45.0, 1e10, {32.0, -100.0}), true},
      {"rotated by 135 degrees", huge, rotated(135.0, 1e10, {164.0, 32.0}), true},
      {"rotated with a huge scale", Box2d::FromXYWH(0.0, 0.0, 1e10, 1e10),
       rotated(45.0, 1e300, {32.0, -100.0}), true},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    EXPECT_THAT(CanReachSurface(c.box, c.deviceFromBox, Vector2d(64.0, 64.0)),
                testing::Eq(c.reaches));
  }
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

constexpr css::RGBA kBlack(0, 0, 0, 255);
constexpr css::RGBA kClear(0, 0, 0, 0);

components::ResolvedPaintServer SolidPaint(const css::Color& color) {
  return PaintServer::Solid{color};
}

/// A reference to a new gradient in \p registry with a stop for each of \p stopColors.
components::PaintResolvedReference GradientPaint(Registry& registry,
                                                 std::initializer_list<css::RGBA> stopColors,
                                                 float stopOpacity = 1.0f) {
  const EntityHandle handle(registry, registry.create());
  auto& gradient = handle.emplace<components::ComputedGradientComponent>();
  for (const css::RGBA& color : stopColors) {
    gradient.stops.push_back(GradientStop{0.0f, css::Color(color), stopOpacity});
  }
  components::PaintResolvedReference paint;
  paint.reference.handle = handle;
  return paint;
}

TEST(PaintLoss, OnlyAPaintThatIsNotTransparentCanLeaveAMark) {
  Registry registry;
  components::PaintResolvedReference pattern;
  pattern.reference.handle = EntityHandle(registry, registry.create());
  components::PaintResolvedReference clearWithFallback = GradientPaint(registry, {kClear});
  clearWithFallback.fallback = css::Color(kBlack);
  components::PaintResolvedReference clearWithClearFallback = GradientPaint(registry, {kClear});
  clearWithClearFallback.fallback = css::Color(kClear);

  struct Case {
    std::string_view label;
    components::ResolvedPaintServer paint;
    css::RGBA currentColor = kBlack;
    double opacity = 1.0;
    bool leavesMark = false;
  };
  const Case cases[] = {
      {.label = "none", .paint = PaintServer::None{}},
      {.label = "black", .paint = SolidPaint(css::Color(kBlack)), .leavesMark = true},
      {.label = "black at opacity 0", .paint = SolidPaint(css::Color(kBlack)), .opacity = 0.0},
      {.label = "black below one level", .paint = SolidPaint(css::Color(kBlack)), .opacity = 1e-3},
      {.label = "transparent", .paint = SolidPaint(css::Color(kClear))},
      {.label = "current color",
       .paint = SolidPaint(css::Color(css::Color::CurrentColor{})),
       .leavesMark = true},
      {.label = "transparent current color",
       .paint = SolidPaint(css::Color(css::Color::CurrentColor{})),
       .currentColor = kClear},
      {.label = "pattern", .paint = pattern, .leavesMark = true},
      {.label = "pattern at opacity 0", .paint = pattern, .opacity = 0.0},
      {.label = "gradient", .paint = GradientPaint(registry, {kClear, kBlack}), .leavesMark = true},
      {.label = "gradient at opacity 0",
       .paint = GradientPaint(registry, {kBlack, kBlack}),
       .opacity = 0.0},
      {.label = "gradient of transparent colors",
       .paint = GradientPaint(registry, {kClear, kClear})},
      {.label = "gradient of stops with opacity 0",
       .paint = GradientPaint(registry, {kBlack, kBlack}, 0.0f)},
      {.label = "gradient without stops", .paint = GradientPaint(registry, {})},
      {.label = "transparent gradient with a fallback",
       .paint = clearWithFallback,
       .leavesMark = true},
      {.label = "transparent gradient with a transparent fallback",
       .paint = clearWithClearFallback},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    EXPECT_THAT(CanLeaveMark(c.paint, c.currentColor, c.opacity), testing::Eq(c.leavesMark));
  }
}

TEST(PaintLoss, AShapeLeavesAMarkOnlyWithThePartsThatItDraws) {
  PaintParams paint;
  paint.fill = SolidPaint(css::Color(kBlack));
  paint.stroke = SolidPaint(css::Color(kBlack));
  EXPECT_THAT(FillCanLeaveMark(paint), testing::IsTrue());
  EXPECT_THAT(StrokeCanLeaveMark(paint, 1.0), testing::IsTrue());
  EXPECT_THAT(StrokeCanLeaveMark(paint, 0.0), testing::IsFalse());

  paint.drawFillComponent = false;
  EXPECT_THAT(FillCanLeaveMark(paint), testing::IsFalse());
  EXPECT_THAT(StrokeCanLeaveMark(paint, 1.0), testing::IsTrue());

  paint.drawStrokeComponent = false;
  EXPECT_THAT(StrokeCanLeaveMark(paint, 1.0), testing::IsFalse());
}

TEST(PaintLoss, ATextRunUsesThePaintOfItsSpan) {
  PaintParams paint;
  paint.fill = SolidPaint(css::Color(kBlack));
  paint.stroke = SolidPaint(css::Color(kBlack));

  components::ComputedTextComponent text;
  text.spans.resize(3);
  text.spans[0].hasComputedPaint = true;
  text.spans[1].hasComputedPaint = true;
  text.spans[1].resolvedFill = SolidPaint(css::Color(kBlack));
  text.spans[1].resolvedStroke = SolidPaint(css::Color(kBlack));
  text.spans[2].hasComputedPaint = true;
  text.spans[2].resolvedFill = SolidPaint(css::Color(kBlack));
  text.spans[2].resolvedStroke = SolidPaint(css::Color(kBlack));
  text.spans[2].opacity = 0.0;
  const auto leavesMark = [&](std::size_t runIndex) {
    return std::pair(TextRunFillCanLeaveMark(paint, text, runIndex),
                     TextRunStrokeCanLeaveMark(paint, text, runIndex));
  };
  EXPECT_THAT(leavesMark(0), testing::Pair(false, false));
  EXPECT_THAT(leavesMark(1), testing::Pair(true, true));
  EXPECT_THAT(leavesMark(2), testing::Pair(false, false));
  EXPECT_THAT(leavesMark(3), testing::Pair(true, true));

  EXPECT_THAT(TextElementFillIsUsed(text, 3), testing::IsFalse());
  EXPECT_THAT(TextElementStrokeIsUsed(text, 3), testing::IsFalse());
  EXPECT_THAT(TextElementFillIsUsed(text, 4), testing::IsTrue());
  EXPECT_THAT(TextElementStrokeIsUsed(text, 4), testing::IsTrue());

  text.spans[0].hasComputedPaint = false;
  EXPECT_THAT(TextElementFillIsUsed(text, 3), testing::IsTrue());
  EXPECT_THAT(leavesMark(0), testing::Pair(true, false));
}

/// A shape of a clip that is the rectangle of \p width by \p height at \p x.
ClipPathShape ClipRectangle(double x, double width, double height, int layer = 0) {
  ClipPathShape shape;
  shape.path = PathBuilder().addRect(Box2d::FromXYWH(x, 0.0, width, height)).build();
  shape.layer = layer;
  return shape;
}

/// The record that ends a group of \p count records.
ClipPathShape ClipGroup(std::size_t count, int layer = 0) {
  ClipPathShape shape;
  shape.layer = layer;
  shape.groupPathCount = count;
  return shape;
}

TEST(PaintLoss, ClipBoundsHoldWhatTheClipShows) {
  struct Case {
    std::string_view label;
    std::optional<Box2d> clipRect;
    std::vector<ClipPathShape> clipPaths;
    Box2d expected;
  };
  const Case cases[] = {
      {"no_clip", std::nullopt, {}, UnclippedBounds()},
      {"rectangle", Box2d::FromXYWH(1, 2, 3, 4), {}, Box2d::FromXYWH(1, 2, 3, 4)},
      {"empty_path", std::nullopt, {ClipPathShape()}, Box2d()},
      {"path_without_an_area", std::nullopt, {ClipRectangle(8, 8, 0)}, Box2d()},
      {"two_shapes",
       std::nullopt,
       {ClipRectangle(0, 8, 8), ClipRectangle(32, 8, 16)},
       Box2d::FromXYWH(0, 0, 40, 16)},
      {"rectangle_and_path",
       Box2d::FromXYWH(4, 0, 64, 4),
       {ClipRectangle(0, 8, 8)},
       Box2d::FromXYWH(4, 0, 4, 4)},
      {"rectangle_beside_the_path",
       Box2d::FromXYWH(16, 0, 8, 8),
       {ClipRectangle(0, 8, 8)},
       Box2d()},
      {"shape_with_its_own_clip",
       std::nullopt,
       {ClipRectangle(0, 8, 8), ClipRectangle(36, 64, 8, 1), ClipRectangle(32, 8, 8)},
       Box2d::FromXYWH(0, 0, 40, 8)},
      {"shape_with_its_own_clip_beside_it",
       std::nullopt,
       {ClipRectangle(0, 8, 8), ClipRectangle(64, 8, 8, 1), ClipRectangle(32, 8, 8)},
       Box2d::FromXYWH(0, 0, 8, 8)},
      {"shape_with_an_empty_clip_two_levels_down",
       std::nullopt,
       {ClipRectangle(64, 8, 8, 2), ClipRectangle(0, 8, 8, 1), ClipRectangle(0, 8, 8)},
       Box2d()},
      {"group_with_its_own_clip",
       std::nullopt,
       {ClipRectangle(4, 8, 8, 1), ClipRectangle(0, 8, 8, 1), ClipRectangle(8, 8, 8, 1),
        ClipGroup(2)},
       Box2d::FromXYWH(4, 0, 8, 8)},
      {"group_with_its_own_clip_beside_it",
       std::nullopt,
       {ClipRectangle(64, 8, 8, 1), ClipRectangle(0, 8, 8, 1), ClipGroup(1)},
       Box2d()},
      {"rectangle_without_a_known_place",
       Box2d(Vector2d(0, 0), Vector2d(kInfinity, 1)),
       {},
       UnclippedBounds()},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    ResolvedClip clip;
    clip.clipRect = c.clipRect;
    clip.clipPaths = c.clipPaths;
    EXPECT_THAT(ClipBounds(clip, Transform2d()), testing::Eq(c.expected));
  }

  ResolvedClip moved;
  moved.clipPaths = {ClipRectangle(0, 8, 8)};
  moved.clipPaths.front().parentFromEntity = Transform2d::Translate(1, 0);
  moved.clipPathUnitsTransform = Transform2d::Scale(2);
  EXPECT_THAT(ClipBounds(moved, Transform2d::Translate(0, 100)),
              testing::Eq(Box2d::FromXYWH(2, 100, 16, 16)));
}

TEST(PaintLoss, OnlyAScopeThatLeavesNoMarkDropsItsRefusals) {
  RendererCssMaskWorkBudget budget;
  budget.recordRefusal();
  {
    const PaintLossScope visible(budget, /*canLeaveMark=*/true);
    budget.recordRefusal();
    const PaintLossScope invisible(budget, /*canLeaveMark=*/false);
    budget.recordRefusal();
  }
  EXPECT_THAT(budget.refusals, testing::Eq(2u));

  {
    PaintLossScope ended(budget, /*canLeaveMark=*/false);
    budget.recordRefusal();
    ended.end();
    budget.recordRefusal();
  }
  EXPECT_THAT(budget.refusals, testing::Eq(3u));

  { const PaintLossScope fromTheStart(budget, /*canLeaveMark=*/false, /*refusalsBefore=*/1); }
  EXPECT_THAT(budget.refusals, testing::Eq(1u));
}

}  // namespace
}  // namespace donner::svg
