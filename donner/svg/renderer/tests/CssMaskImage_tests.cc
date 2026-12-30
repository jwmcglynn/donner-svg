#include "donner/svg/renderer/CssMaskImage.h"

#include <gmock/gmock.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <ostream>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/svg/properties/MaskLayers.h"

namespace donner::svg {

/// Prints a stop as `offset:coverage` in test failures.
void PrintTo(const CssMaskGradient::Stop& stop, std::ostream* os) {
  *os << stop.offset << ":" << stop.coverage;
}

namespace {

using components::ResolvedMaskLayer;
using testing::AllOf;
using testing::DoubleNear;
using testing::Each;
using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::Optional;
using testing::SizeIs;
using testing::VariantWith;

constexpr double kTolerance = 1e-9;

auto Near(double value) {
  return DoubleNear(value, kTolerance);
}

auto StopIs(double offset, double coverage) {
  return AllOf(Field("offset", &CssMaskGradient::Stop::offset, Near(offset)),
               Field("coverage", &CssMaskGradient::Stop::coverage, Near(coverage)));
}

auto IsUniform(double coverage) {
  return Field("geometry", &CssMaskGradient::geometry,
               VariantWith<CssMaskGradient::Uniform>(
                   Field("coverage", &CssMaskGradient::Uniform::coverage, Near(coverage))));
}

auto IsLinear(const Vector2d& start, const Vector2d& end) {
  return Field(
      "geometry", &CssMaskGradient::geometry,
      VariantWith<CssMaskGradient::Linear>(AllOf(
          Field("start", &CssMaskGradient::Linear::start, Vector2Eq(Near(start.x), Near(start.y))),
          Field("end", &CssMaskGradient::Linear::end, Vector2Eq(Near(end.x), Near(end.y))))));
}

auto IsRadial(double innerRadius, double outerRadius) {
  return Field(
      "geometry", &CssMaskGradient::geometry,
      VariantWith<CssMaskGradient::Radial>(
          AllOf(Field("innerRadius", &CssMaskGradient::Radial::innerRadius, Near(innerRadius)),
                Field("outerRadius", &CssMaskGradient::Radial::outerRadius, Near(outerRadius)))));
}

auto HasSpread(GradientSpreadMethod spreadMethod) {
  return Field("spreadMethod", &CssMaskGradient::spreadMethod, Eq(spreadMethod));
}

template <typename Matcher>
auto StopsAre(Matcher matcher) {
  return Field("stops", &CssMaskGradient::stops, matcher);
}

Lengthd Px(double value) {
  return Lengthd(value, Lengthd::Unit::Px);
}

Lengthd Percent(double value) {
  return Lengthd(value, Lengthd::Unit::Percent);
}

css::Color Alpha(std::uint8_t alpha) {
  return css::Color(css::RGBA(255, 255, 255, alpha));
}

CssGradientStop Stop(std::uint8_t alpha, std::optional<Lengthd> position = std::nullopt) {
  return CssGradientStop{.color = Alpha(alpha), .position = position, .transitionHint = {}};
}

CssLinearGradient ToRight(std::vector<CssGradientStop> stops) {
  CssLinearGradient gradient;
  gradient.angleDeg = 90.0;
  gradient.stops = std::move(stops);
  return gradient;
}

CssRadialGradient Circle(double radius, std::vector<CssGradientStop> stops) {
  CssRadialGradient gradient;
  gradient.shape = CssRadialGradient::Shape::Circle;
  gradient.extent = CssRadialGradient::Extent::Explicit;
  gradient.radiusX = Px(radius);
  gradient.stops = std::move(stops);
  return gradient;
}

CssRadialGradient Ellipse(double radiusX, double radiusY, std::vector<CssGradientStop> stops) {
  CssRadialGradient gradient;
  gradient.extent = CssRadialGradient::Extent::Explicit;
  gradient.radiusX = Px(radiusX);
  gradient.radiusY = Px(radiusY);
  gradient.stops = std::move(stops);
  return gradient;
}

template <typename Gradient>
CssMaskGradient Resolve(const Gradient& gradient, const Vector2d& tileSize = Vector2d(100, 100),
                        MaskMode mode = MaskMode::MatchSource,
                        const Transform2d& deviceFromTile = Transform2d()) {
  ResolvedMaskLayer layer;
  layer.cssImage = &gradient;
  layer.mode = mode;
  return ResolveCssMaskGradient(layer, tileSize, Box2d::WithSize(tileSize), deviceFromTile,
                                FontMetrics(), css::RGBA(0, 0, 0, 255));
}

/// Position of \p point on the gradient line of the radial gradient \p resolved, where 1 is the
/// last stop.
double RadialOffsetAt(const CssMaskGradient& resolved, const Vector2d& point) {
  const auto* radial = std::get_if<CssMaskGradient::Radial>(&resolved.geometry);
  if (!radial) {
    ADD_FAILURE() << "The gradient is not radial";
    return 0.0;
  }
  return radial->tileFromCircle.inverse().transformPosition(point).length() / radial->outerRadius;
}

RadialClipPath::Position PositionPx(double offset) {
  return RadialClipPath::Position{Px(offset), false};
}

ResolvedMaskLayer TiledLayer(const Vector2d& size, MaskRepeatKeyword repeat) {
  ResolvedMaskLayer layer;
  layer.size.width = Px(size.x);
  layer.size.height = Px(size.y);
  layer.repeat = MaskRepeat{repeat, repeat};
  return layer;
}

std::optional<CssMaskTiling> ResolveTiling(const ResolvedMaskLayer& layer,
                                           const Box2d& originBox = Box2d::FromXYWH(10, 20, 100,
                                                                                    50)) {
  return ResolveCssMaskTiling(layer, originBox, FontMetrics());
}

auto TilingIs(const Box2d& tile, const Vector2d& period, bool repeats) {
  return Optional(
      AllOf(Field("tile", &CssMaskTiling::tile,
                  BoxEq(Vector2Eq(Near(tile.topLeft.x), Near(tile.topLeft.y)),
                        Vector2Eq(Near(tile.bottomRight.x), Near(tile.bottomRight.y)))),
            Field("period", &CssMaskTiling::period, Vector2Eq(Near(period.x), Near(period.y))),
            Field("repeatX", &CssMaskTiling::repeatX, Eq(repeats)),
            Field("repeatY", &CssMaskTiling::repeatY, Eq(repeats))));
}

TEST(CssMaskImageTiling, AutoSizeFillsThePositioningArea) {
  EXPECT_THAT(ResolveTiling(ResolvedMaskLayer{}),
              TilingIs(Box2d::FromXYWH(10, 20, 100, 50), Vector2d(100, 50), true));
}

TEST(CssMaskImageTiling, CoverAndContainFillThePositioningArea) {
  for (const MaskSize::Mode mode : {MaskSize::Mode::Cover, MaskSize::Mode::Contain}) {
    SCOPED_TRACE(testing::Message() << "mode=" << static_cast<int>(mode));
    ResolvedMaskLayer layer;
    layer.size.mode = mode;
    EXPECT_THAT(ResolveTiling(layer),
                TilingIs(Box2d::FromXYWH(10, 20, 100, 50), Vector2d(100, 50), true));
  }
}

TEST(CssMaskImageTiling, RepeatsOnOneAxisOnly) {
  ResolvedMaskLayer layer = TiledLayer(Vector2d(20, 10), MaskRepeatKeyword::Repeat);
  layer.repeat.y = MaskRepeatKeyword::NoRepeat;
  EXPECT_THAT(ResolveTiling(layer), Optional(AllOf(Field(&CssMaskTiling::repeatX, Eq(true)),
                                                   Field(&CssMaskTiling::repeatY, Eq(false)))));
  std::swap(layer.repeat.x, layer.repeat.y);
  EXPECT_THAT(ResolveTiling(layer), Optional(AllOf(Field(&CssMaskTiling::repeatX, Eq(false)),
                                                   Field(&CssMaskTiling::repeatY, Eq(true)))));
}

TEST(CssMaskImageTiling, PositionPercentagesUseTheRemainingSpace) {
  ResolvedMaskLayer layer = TiledLayer(Vector2d(20, 10), MaskRepeatKeyword::NoRepeat);
  layer.position.x = RadialClipPath::Position{Percent(50), false};
  layer.position.y = RadialClipPath::Position{Px(5), true};
  EXPECT_THAT(ResolveTiling(layer),
              TilingIs(Box2d::FromXYWH(50, 55, 20, 10), Vector2d(20, 10), false));
}

TEST(CssMaskImageTiling, SpaceDistributesWholeTilesAndIgnoresThePosition) {
  ResolvedMaskLayer layer = TiledLayer(Vector2d(30, 20), MaskRepeatKeyword::Space);
  layer.position.x = PositionPx(7);
  layer.position.y = PositionPx(7);
  // Three tiles of 30 fit in 100, and two tiles of 20 fit in 50.
  EXPECT_THAT(ResolveTiling(layer),
              TilingIs(Box2d::FromXYWH(10, 20, 30, 20), Vector2d(35, 30), true));
}

TEST(CssMaskImageTiling, SpaceWithRoomForOneTileUsesThePosition) {
  ResolvedMaskLayer layer = TiledLayer(Vector2d(60, 40), MaskRepeatKeyword::Space);
  layer.position.x = PositionPx(7);
  layer.position.y = PositionPx(3);
  EXPECT_THAT(ResolveTiling(layer),
              TilingIs(Box2d::FromXYWH(17, 23, 60, 40), Vector2d(60, 40), false));
}

TEST(CssMaskImageTiling, SpaceKeepsTilesThatFitExactlyDespiteRounding) {
  const ResolvedMaskLayer layer = TiledLayer(Vector2d(0.1, 0.1), MaskRepeatKeyword::Space);
  EXPECT_THAT(ResolveTiling(layer, Box2d::FromXYWH(0, 0, 0.3, 0.3)),
              TilingIs(Box2d::FromXYWH(0, 0, 0.1, 0.1), Vector2d(0.1, 0.1), true));
}

TEST(CssMaskImageTiling, RoundResizesTilesToFitAWholeNumber) {
  // 100 / 30 rounds to 3 tiles, and 50 / 80 rounds to 1.
  EXPECT_THAT(ResolveTiling(TiledLayer(Vector2d(30, 80), MaskRepeatKeyword::Round)),
              TilingIs(Box2d::FromXYWH(10, 20, 100.0 / 3.0, 50), Vector2d(100.0 / 3.0, 50), true));
}

TEST(CssMaskImageTiling, RoundOnOneAxisScalesTheAutoAxis) {
  ResolvedMaskLayer layer;
  layer.size.width = Px(40);
  layer.repeat = MaskRepeat{MaskRepeatKeyword::Round, MaskRepeatKeyword::Repeat};
  // 100 / 40 rounds to 3 tiles, so the automatic height of 50 shrinks by the same ratio.
  const double width = 100.0 / 3.0;
  EXPECT_THAT(ResolveTiling(layer), TilingIs(Box2d::FromXYWH(10, 20, width, 50.0 * width / 40.0),
                                             Vector2d(width, 50.0 * width / 40.0), true));
}

TEST(CssMaskImageTiling, UnusableSizesPaintNothing) {
  const double infinity = std::numeric_limits<double>::infinity();
  EXPECT_EQ(ResolveTiling(TiledLayer(Vector2d(0, 10), MaskRepeatKeyword::Repeat)), std::nullopt);
  EXPECT_EQ(ResolveTiling(TiledLayer(Vector2d(-5, 10), MaskRepeatKeyword::Round)), std::nullopt);
  EXPECT_EQ(ResolveTiling(TiledLayer(Vector2d(infinity, 10), MaskRepeatKeyword::Repeat)),
            std::nullopt);
  EXPECT_EQ(ResolveTiling(ResolvedMaskLayer{}, Box2d::FromXYWH(0, 0, 0, 10)), std::nullopt);
}

TEST(CssMaskImageTiling, SizesThatCannotBeDrawnPaintNothing) {
  for (const double size : {1e-310, 1e-40, 1e40, 1e300}) {
    SCOPED_TRACE(size);
    for (const MaskRepeatKeyword repeat :
         {MaskRepeatKeyword::Repeat, MaskRepeatKeyword::Space, MaskRepeatKeyword::NoRepeat}) {
      EXPECT_EQ(ResolveTiling(TiledLayer(Vector2d(size, 10), repeat)), std::nullopt);
    }
  }
}

TEST(CssMaskImageGradient, LinearGradientSpansTheTile) {
  EXPECT_THAT(Resolve(ToRight({Stop(255), Stop(0)})),
              AllOf(IsLinear(Vector2d(0, 50), Vector2d(100, 50)),
                    StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0))),
                    HasSpread(GradientSpreadMethod::Pad)));
}

TEST(CssMaskImageGradient, CornerDirectionPutsTheMidpointOnTheOtherCorners) {
  CssLinearGradient gradient = ToRight({Stop(255), Stop(0)});
  gradient.directionKind = CssLinearGradient::DirectionKind::ToSideOrCorner;
  gradient.toX = 1;
  gradient.toY = 1;
  const CssMaskGradient resolved = Resolve(gradient, Vector2d(200, 100));

  const auto* linear = std::get_if<CssMaskGradient::Linear>(&resolved.geometry);
  ASSERT_NE(linear, nullptr);
  const Vector2d line = linear->end - linear->start;
  const auto offsetOf = [&](const Vector2d& point) {
    return (point - linear->start).dot(line) / line.dot(line);
  };
  EXPECT_THAT(offsetOf(Vector2d(0, 0)), Near(0));
  EXPECT_THAT(offsetOf(Vector2d(200, 0)), Near(0.5));
  EXPECT_THAT(offsetOf(Vector2d(0, 100)), Near(0.5));
  EXPECT_THAT(offsetOf(Vector2d(200, 100)), Near(1));
}

TEST(CssMaskImageGradient, LuminanceModeUsesTheColorOfTheStop) {
  const CssLinearGradient gradient =
      ToRight({CssGradientStop{.color = css::Color(css::RGBA(0, 255, 0, 255))},
               CssGradientStop{.color = css::Color(css::RGBA(0, 0, 0, 255))}});
  EXPECT_THAT(Resolve(gradient, Vector2d(100, 100), MaskMode::Luminance),
              StopsAre(ElementsAre(StopIs(0, 0.7152), StopIs(1, 0))));
  EXPECT_THAT(Resolve(gradient, Vector2d(100, 100), MaskMode::MatchSource), IsUniform(1));
}

TEST(CssMaskImageGradient, StopPositionsAreFixedUp) {
  // The third stop is before the second one, and the fourth has no position.
  EXPECT_THAT(Resolve(ToRight({Stop(255), Stop(0, Px(60)), Stop(255, Percent(20)), Stop(51),
                               Stop(0, Percent(80))})),
              StopsAre(ElementsAre(StopIs(0, 1), StopIs(0.75, 0), StopIs(0.75, 1),
                                   StopIs(0.875, 0.2), StopIs(1, 0))));
}

TEST(CssMaskImageGradient, HardStopAtTheEndKeepsTheOuterCoverage) {
  // Both stops are at 50, so the gradient needs room before and after them.
  const CssMaskGradient resolved = Resolve(ToRight({Stop(255, Px(50)), Stop(0, Px(50))}));
  EXPECT_THAT(resolved, AllOf(IsLinear(Vector2d(-50, 50), Vector2d(150, 50)),
                              StopsAre(ElementsAre(StopIs(0.5, 1), StopIs(0.5, 0)))));
}

TEST(CssMaskImageGradient, TransitionHintFollowsThePowerCurve) {
  CssLinearGradient gradient = ToRight({Stop(0), Stop(255)});
  gradient.stops[1].transitionHint = Percent(25);
  const CssMaskGradient resolved = Resolve(gradient);

  // With the hint at a quarter, the exponent is one half.
  ASSERT_THAT(resolved.stops, SizeIs(16));
  for (const CssMaskGradient::Stop& stop : resolved.stops) {
    EXPECT_THAT(stop.coverage, Near(std::sqrt(stop.offset))) << "offset " << stop.offset;
  }
}

TEST(CssMaskImageGradient, TransitionHintOnAStopMakesAHardEdge) {
  CssLinearGradient gradient = ToRight({Stop(0), Stop(255)});
  gradient.stops[1].transitionHint = Percent(0);
  EXPECT_THAT(Resolve(gradient),
              StopsAre(ElementsAre(StopIs(0.5, 0), StopIs(0.5, 1), StopIs(1, 1))));
  gradient.stops[1].transitionHint = Percent(100);
  EXPECT_THAT(Resolve(gradient),
              StopsAre(ElementsAre(StopIs(0, 0), StopIs(0.5, 0), StopIs(0.5, 1))));
}

TEST(CssMaskImageGradient, RepeatingLinearGradientSpansOneRepetition) {
  CssLinearGradient gradient = ToRight({Stop(255, Px(10)), Stop(0, Px(30))});
  gradient.repeating = true;
  EXPECT_THAT(Resolve(gradient), AllOf(IsLinear(Vector2d(10, 0), Vector2d(30, 0)),
                                       StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0))),
                                       HasSpread(GradientSpreadMethod::Repeat)));
}

TEST(CssMaskImageGradient, RepeatingLinearGradientStartsNearTheOrigin) {
  CssLinearGradient gradient = ToRight({Stop(255, Px(1e6 + 25)), Stop(0, Px(1e6 + 75))});
  gradient.repeating = true;
  EXPECT_THAT(Resolve(gradient), IsLinear(Vector2d(25, 0), Vector2d(75, 0)));
}

TEST(CssMaskImageGradient, InvisibleRepetitionIsItsAverage) {
  CssLinearGradient gradient = ToRight({Stop(255, Px(0)), Stop(255, Px(0.45)), Stop(0, Px(0.5))});
  gradient.repeating = true;
  // Weighted by length: 90% at full coverage and 10% at half.
  EXPECT_THAT(Resolve(gradient), IsUniform(0.95));
  // The same repetition is visible when it covers five device pixels.
  EXPECT_THAT(Resolve(gradient, Vector2d(100, 100), MaskMode::Alpha, Transform2d::Scale(10.0)),
              IsLinear(Vector2d(0, 0), Vector2d(0.5, 0)));
}

TEST(CssMaskImageGradient, RepetitionWithoutLengthWeighsItsStopsEqually) {
  CssLinearGradient gradient = ToRight({Stop(255, Px(5)), Stop(255, Px(5)), Stop(0, Px(5))});
  gradient.repeating = true;
  EXPECT_THAT(Resolve(gradient), IsUniform(0.75));
}

TEST(CssMaskImageGradient, RadialGradientMapsACircleToTheEllipse) {
  CssRadialGradient gradient;
  gradient.extent = CssRadialGradient::Extent::ClosestSide;
  gradient.stops = {Stop(255), Stop(0)};
  const CssMaskGradient resolved = Resolve(gradient, Vector2d(200, 100));
  EXPECT_THAT(resolved, StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0))));
  EXPECT_THAT(RadialOffsetAt(resolved, Vector2d(100, 50)), Near(0));
  EXPECT_THAT(RadialOffsetAt(resolved, Vector2d(100, 100)), Near(1));
  EXPECT_THAT(RadialOffsetAt(resolved, Vector2d(200, 50)), Near(1));
}

TEST(CssMaskImageGradient, CornerExtentsUseTheCornerDistance) {
  CssRadialGradient gradient;
  gradient.stops = {Stop(255), Stop(0)};
  const CssMaskGradient ellipse = Resolve(gradient, Vector2d(200, 100));
  EXPECT_THAT(RadialOffsetAt(ellipse, Vector2d(200, 100)), Near(1));
  EXPECT_THAT(RadialOffsetAt(ellipse, Vector2d(200, 50)), Near(1 / std::numbers::sqrt2));
  gradient.shape = CssRadialGradient::Shape::Circle;
  EXPECT_THAT(Resolve(gradient, Vector2d(200, 100)), IsRadial(0, std::hypot(100, 50)));
}

TEST(CssMaskImageGradient, RadialStopsBeforeTheCenterAreCutOff) {
  // Coverage falls from 1 at -10 to 0 at 10, so the center has half.
  EXPECT_THAT(Resolve(Circle(40, {Stop(255, Px(-20)), Stop(255, Px(-10)), Stop(0, Px(10))})),
              AllOf(IsRadial(0, 10), StopsAre(ElementsAre(StopIs(0, 0.5), StopIs(1, 0)))));
  EXPECT_THAT(Resolve(Circle(40, {Stop(255, Px(-20)), Stop(51, Px(-10))})), IsUniform(0.2));
}

TEST(CssMaskImageGradient, RepeatingRadialGradientStartsAtAPositiveRadius) {
  CssRadialGradient gradient = Circle(40, {Stop(255, Px(-5)), Stop(0, Px(15))});
  gradient.repeating = true;
  EXPECT_THAT(Resolve(gradient),
              AllOf(IsRadial(15, 35), StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0))),
                    HasSpread(GradientSpreadMethod::Repeat)));
}

TEST(CssMaskImageGradient, EndingShapeWithoutSizeShowsTheLastStop) {
  EXPECT_THAT(Resolve(Circle(0, {Stop(255), Stop(51)})), IsUniform(0.2));
}

// The parser rejects a negative radius that is written directly. The result of a math function is
// clamped to 0.
TEST(CssMaskImageGradient, NegativeRadiusIsClampedToZero) {
  EXPECT_THAT(Resolve(Circle(-1, {Stop(255), Stop(51)})), IsUniform(0.2));
  EXPECT_THAT(Resolve(Circle(-1, {Stop(255), Stop(51, Px(10))})),
              AllOf(IsRadial(0, 10), StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0.2)))));
  EXPECT_THAT(Resolve(Ellipse(40, -1, {Stop(255), Stop(51)})), IsUniform(0.2));
  EXPECT_THAT(Resolve(Ellipse(-1, 40, {Stop(255), Stop(51)})), IsUniform(0.2));
}

TEST(CssMaskImageGradient, CircleWithoutRadiusKeepsStopsAtAbsolutePositions) {
  for (const double radius : {0.0, 1e-12, 1e-310}) {
    SCOPED_TRACE(radius);
    EXPECT_THAT(Resolve(Circle(radius, {Stop(255), Stop(51, Px(10))})),
                AllOf(IsRadial(0, 10), StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0.2)))));
  }
}

TEST(CssMaskImageGradient, EllipseWithoutWidthIsAMirroredHorizontalGradient) {
  CssRadialGradient closestSide = Ellipse(0, 0, {Stop(255), Stop(51, Px(10))});
  closestSide.extent = CssRadialGradient::Extent::ClosestSide;
  closestSide.center.x.offset = Px(0);
  for (const CssRadialGradient& gradient :
       {Ellipse(0, 0, closestSide.stops), Ellipse(0, 40, closestSide.stops),
        Ellipse(1e-12, 40, closestSide.stops), closestSide}) {
    const CssMaskGradient resolved = Resolve(gradient);
    EXPECT_THAT(resolved, StopsAre(ElementsAre(StopIs(0, 1), StopIs(1, 0.2))));

    // The gradient depends on the horizontal distance from the center only.
    const auto* radial = std::get_if<CssMaskGradient::Radial>(&resolved.geometry);
    ASSERT_NE(radial, nullptr);
    EXPECT_THAT(radial->innerRadius, Eq(0));
    const double centerX = radial->tileFromCircle.transformPosition(Vector2d()).x;
    for (const Vector2d& offset : {Vector2d(10, 0), Vector2d(10, 100), Vector2d(-10, 100)}) {
      EXPECT_THAT(RadialOffsetAt(resolved, Vector2d(centerX, 0) + offset), DoubleNear(1, 1e-6))
          << "offset " << offset;
    }
  }
}

TEST(CssMaskImageGradient, RepeatingEllipseWithoutWidthRepeatsAbsolutePositions) {
  CssRadialGradient gradient = Ellipse(0, 40, {Stop(255, Px(5)), Stop(0, Px(15))});
  gradient.repeating = true;
  const CssMaskGradient resolved = Resolve(gradient);
  EXPECT_THAT(resolved, HasSpread(GradientSpreadMethod::Repeat));
  // The center is at 50.
  EXPECT_THAT(RadialOffsetAt(resolved, Vector2d(65, 50)), Near(1));
  const auto* radial = std::get_if<CssMaskGradient::Radial>(&resolved.geometry);
  ASSERT_NE(radial, nullptr);
  EXPECT_THAT(radial->innerRadius / radial->outerRadius, Near(1.0 / 3.0));
}

TEST(CssMaskImageGradient, EllipseWithoutWidthPutsPercentagesAtTheCenter) {
  CssRadialGradient gradient =
      Ellipse(0, 40, {Stop(255, Percent(0)), Stop(255, Percent(90)), Stop(0, Percent(100))});
  EXPECT_THAT(Resolve(gradient), IsUniform(0));
  // The stops are all at the center, so the average color counts them as equally spaced.
  gradient.repeating = true;
  EXPECT_THAT(Resolve(gradient), IsUniform(0.75));
}

TEST(CssMaskImageGradient, EllipseWithoutHeightIsUniform) {
  CssRadialGradient gradient =
      Ellipse(40, 0, {Stop(255, Percent(0)), Stop(255, Percent(90)), Stop(0, Percent(100))});
  EXPECT_THAT(Resolve(gradient), IsUniform(0));
  gradient.repeating = true;
  EXPECT_THAT(Resolve(gradient), IsUniform(0.95));
}

// A `viewBox` that is stretched to a square can make a circle of a flat or narrow ellipse.
TEST(CssMaskImageGradient, EllipseThatIsACircleOnTheDeviceKeepsItsStops) {
  struct Case {
    Vector2d radii;
    Transform2d deviceFromTile;
  };
  for (const Case& testCase : {Case{Vector2d(2e6, 1), Transform2d::Scale(1.6e-5, 32)},
                               Case{Vector2d(1, 2e6), Transform2d::Scale(32, 1.6e-5)}}) {
    SCOPED_TRACE(testing::Message() << "radii=" << testCase.radii);
    const CssMaskGradient resolved =
        Resolve(Ellipse(testCase.radii.x, testCase.radii.y, {Stop(255), Stop(0)}),
                testCase.radii * 2.0, MaskMode::Alpha, testCase.deviceFromTile);
    EXPECT_THAT(resolved.stops, ElementsAre(StopIs(0, 1), StopIs(1, 0)));

    const auto* radial = std::get_if<CssMaskGradient::Radial>(&resolved.geometry);
    ASSERT_NE(radial, nullptr);
    const Transform2d deviceFromCircle = radial->tileFromCircle * testCase.deviceFromTile;
    for (const Vector2d& direction : {Vector2d(1, 0), Vector2d(0, 1)}) {
      EXPECT_THAT(deviceFromCircle.transformVector(direction * radial->outerRadius),
                  Vector2Eq(Near(direction.x * 32), Near(direction.y * 32)));
    }
  }
}

TEST(CssMaskImageGradient, EllipseWithoutAVisibleHeightIsUniform) {
  const std::vector<CssGradientStop> stops = {Stop(255), Stop(51)};
  EXPECT_THAT(Resolve(Ellipse(40, 1e-5, stops)), IsUniform(0.2));
  EXPECT_THAT(Resolve(Ellipse(1e9, 1e-5, stops)), IsUniform(0.2));
  // The same height is visible when it covers many device pixels.
  EXPECT_THAT(Resolve(Ellipse(40, 1e-5, stops), Vector2d(100, 100), MaskMode::Alpha,
                      Transform2d::Scale(1.0, 1e6))
                  .stops,
              ElementsAre(StopIs(0, 1), StopIs(1, 0.2)));
}

TEST(CssMaskImageGradient, LongEllipseWithAFarCenterKeepsItsShape) {
  CssRadialGradient wide = Ellipse(1e7, 32, {Stop(255), Stop(0)});
  wide.center.x.offset = Px(-5e6);
  EXPECT_THAT(RadialOffsetAt(Resolve(wide), Vector2d(0, 50)), Near(0.5));
  CssRadialGradient tall = Ellipse(32, 1e7, {Stop(255), Stop(0)});
  tall.center.y.offset = Px(-5e6);
  EXPECT_THAT(RadialOffsetAt(Resolve(tall), Vector2d(50, 0)), Near(0.5));
  // An ellipse without a width is infinitely tall.
  CssRadialGradient narrow = Ellipse(0, 10, {Stop(255), Stop(0, Px(16))});
  narrow.center.y.offset = Px(-1e6);
  EXPECT_THAT(RadialOffsetAt(Resolve(narrow), Vector2d(50 + 16, 0)), DoubleNear(1.0, 1e-4));
}

TEST(CssMaskImageGradient, ExtremePositionsStayFinite) {
  const CssMaskGradient resolved =
      Resolve(Circle(10, {Stop(255, Px(1)), Stop(0, Px(5)), Stop(255, Px(1e308))}));
  EXPECT_THAT(resolved.stops, SizeIs(testing::Ge(3)));
  EXPECT_THAT(resolved.stops, Each(Field(&CssMaskGradient::Stop::offset,
                                         AllOf(testing::Ge(0.0), testing::Le(1.0)))));
}

TEST(CssMaskImageGradient, GeometryOutOfRangeCannotBeDrawn) {
  const auto isUndrawable = Field("geometry", &CssMaskGradient::geometry,
                                  VariantWith<CssMaskGradient::Undrawable>(testing::_));
  CssRadialGradient farCenter = Circle(10, {Stop(255), Stop(0)});
  farCenter.center.x.offset = Px(1e40);
  EXPECT_THAT(Resolve(farCenter), isUndrawable);
  EXPECT_THAT(Resolve(Circle(1e39, {Stop(255), Stop(0)})), isUndrawable);
  CssRadialGradient repeating = Circle(1e39, {Stop(255), Stop(0)});
  repeating.repeating = true;
  EXPECT_THAT(Resolve(repeating), isUndrawable);
  EXPECT_THAT(Resolve(ToRight({Stop(255), Stop(0)}), Vector2d(1e30, 1e30)), isUndrawable);
  EXPECT_THAT(Resolve(ToRight({Stop(255, Px(-1e308)), Stop(0, Px(5)), Stop(255, Px(1e308))})),
              isUndrawable);

  // Stops that are too close together for a renderer.
  EXPECT_THAT(Resolve(ToRight({Stop(0, Px(1)), Stop(255, Px(1.00002))})), isUndrawable);
  EXPECT_THAT(Resolve(ToRight({Stop(0, Px(1)), Stop(255, Px(1.001))})), testing::Not(isUndrawable));

  // One coverage needs no geometry.
  EXPECT_THAT(Resolve(Circle(1e39, {Stop(255), Stop(255)})), IsUniform(1));
}

TEST(CssMaskImageGradient, StopCostCoversEveryResolvedStop) {
  CssLinearGradient gradient = ToRight({Stop(0), Stop(255), Stop(0)});
  gradient.stops[1].transitionHint = Percent(10);
  gradient.stops[2].transitionHint = Percent(80);
  ResolvedMaskLayer layer;
  layer.cssImage = &gradient;
  EXPECT_GE(CssMaskLayerStopCost(layer), Resolve(gradient).stops.size());
}

}  // namespace
}  // namespace donner::svg
