#include "donner/svg/SVGPathElement.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <optional>
#include <string_view>

#include "donner/base/Path.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/core/tests/PathTestUtils.h"
#include "donner/svg/tests/ParserTestUtils.h"

using testing::ElementsAre;
using testing::Eq;
using testing::Optional;

namespace donner::svg {

using Command = Path::Command;
using CommandType = Path::Verb;

namespace {

MATCHER(ComputedSplineIsEmpty, "") {
  return !arg.element.computedSpline().has_value();
}

MATCHER_P(ComputedSplineIs, matchers, "") {
  const auto maybeSpline = arg.element.computedSpline();
  if (maybeSpline) {
    return testing::ExplainMatchResult(matchers, maybeSpline.value(), result_listener);
  } else {
    *result_listener << "spline is empty";
    return false;
  }
}

}  // namespace

TEST(SVGPathElementTests, Defaults) {
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(  //
                  "<path />"),
              ComputedSplineIsEmpty());
  EXPECT_EQ(instantiateSubtreeElementAs<SVGPathElement>("<path />")->d(), "");
  EXPECT_DOUBLE_EQ(instantiateSubtreeElementAs<SVGPathElement>("<path />")->computedPathLength(),
                   0.0);
}

TEST(SVGPathElementTests, Simple) {
  EXPECT_THAT(
      instantiateSubtreeElementAs<SVGPathElement>(  //
          R"(<path d="M 0 0 z" />)"),
      ComputedSplineIs(PointsAndCommandsAre(
          ElementsAre(Vector2d::Zero()),  //
          ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::ClosePath, 0}))));
}

TEST(SVGPathElementTests, PresentationAttributes) {
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path />
      <style>
        path {
          d: none;
        }
      </style>
    )"),
              ComputedSplineIsEmpty());

  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path />
      <style d="M 0 0 z">
        path {
          d: none;
        }
      </style>
    )"),
              ComputedSplineIsEmpty())
      << "CSS should override presentation attributes.";

  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path />
      <style>
        path {
          d: "M 1 1 L 2 3";
        }
      </style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 3)),  //
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));
}

TEST(SVGPathElementTests, DAttributeAndSetters) {
  auto fragment = instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 3 4" />)");

  EXPECT_EQ(fragment->d(), "M 0 0 L 3 4");
  EXPECT_DOUBLE_EQ(fragment->computedPathLength(), 5.0);
  EXPECT_EQ(fragment->pathLength(), std::nullopt);

  fragment->setPathLength(42.0);
  EXPECT_THAT(fragment->pathLength(), Optional(42.0));
  fragment->setPathLength(std::nullopt);
  EXPECT_EQ(fragment->pathLength(), std::nullopt);

  fragment->setD("M 1 1 L 2 2");
  EXPECT_EQ(fragment->d(), "M 1 1 L 2 2");
  ASSERT_TRUE(fragment->computedSpline().has_value());

  const Path spline = PathBuilder().moveTo(Vector2d(10, 20)).lineTo(Vector2d(30, 40)).build();
  fragment->setSpline(spline);
  EXPECT_EQ(fragment->d(), spline.toSVGPathData());
  ASSERT_TRUE(fragment->computedSpline().has_value());
  EXPECT_THAT(fragment->computedSpline().value(),
              PointsAndCommandsAre(
                  ElementsAre(Vector2d(10, 20), Vector2d(30, 40)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1})));
}

TEST(SVGPathElementTests, SetAttributeDInvalidatesComputedSpline) {
  auto fragment = instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 3 4" />)");

  // Instantiate the computed spline from the original path data.
  ASSERT_TRUE(fragment->computedSpline().has_value());
  EXPECT_THAT(fragment->computedSpline().value(),
              PointsAndCommandsAre(
                  ElementsAre(Vector2d(0, 0), Vector2d(3, 4)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1})));

  // Setting "d" through the generic attribute path - the same route the editor's
  // structured-editing commands use - must invalidate the cached computed spline,
  // matching setD(). A stale spline here is what made editor overlay chrome lag one
  // gesture behind the live path.
  fragment->setAttribute("d", "M 1 1 L 2 2");
  ASSERT_TRUE(fragment->computedSpline().has_value());
  EXPECT_THAT(fragment->computedSpline().value(),
              PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 2)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1})));

  ASSERT_TRUE(fragment->worldBounds().has_value());
  EXPECT_EQ(fragment->worldBounds()->topLeft, Vector2d(1, 1));
  EXPECT_EQ(fragment->worldBounds()->bottomRight, Vector2d(2, 2));
}

TEST(SVGPathElementTests, DReturnsEmptyWhenPathComponentRemoved) {
  SVGDocument document;
  SVGPathElement path = SVGPathElement::Create(document);
  path.entityHandle().remove<components::PathComponent>();
  EXPECT_EQ(path.d(), "");
}

TEST(SVGPathElementTests, WorldBounds) {
  auto fragment = instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 1 2 L 5 8" />)");

  ASSERT_TRUE(fragment->worldBounds().has_value());
  const Box2d bounds = fragment->worldBounds().value();
  EXPECT_EQ(bounds.topLeft, Vector2d(1, 2));
  EXPECT_EQ(bounds.bottomRight, Vector2d(5, 8));
}

TEST(SVGPathElementTests, CssPathDataCascadeOrderAndInvalidFallback) {
  // Invalid CSS `d` falls back to the presentation attribute.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" />
      <style>
        path { d: invalid; }
      </style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(0, 0), Vector2d(5, 5)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  // Valid then invalid CSS `d`: invalid declaration is discarded so earlier valid CSS `d` wins.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" />
      <style>
        path { d: "M 1 1 L 2 3"; }
        path { d: invalid; }
      </style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 3)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  // Invalid then valid CSS `d`: valid declaration wins.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" />
      <style>
        path { d: invalid; }
        path { d: "M 1 1 L 2 3"; }
      </style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 3)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  // Later valid CSS `d` across two <style> elements overrides earlier valid CSS `d`.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" />
      <style>path { d: "M 1 1 L 2 3"; }</style>
      <style>path { d: "M 4 4 L 8 8"; }</style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(4, 4), Vector2d(8, 8)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  // Invalid CSS `d` in a later <style> element falls back to a valid CSS `d` in an earlier sheet.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" />
      <style>path { d: "M 1 1 L 2 3"; }</style>
      <style>path { d: invalid; }</style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 3)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  // Inline `style` beats a normal stylesheet rule, while an invalid inline `style` falls back to
  // the stylesheet rule, and an `!important` stylesheet rule beats normal inline `style`.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" style="d: 'M 7 7 L 9 9'" />
      <style>path { d: "M 1 1 L 2 3"; }</style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(7, 7), Vector2d(9, 9)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" style="d: invalid" />
      <style>path { d: "M 1 1 L 2 3"; }</style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 3)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" style="d: 'M 7 7 L 9 9'" />
      <style>path { d: "M 1 1 L 2 3" !important; }</style>
    )"),
              ComputedSplineIs(PointsAndCommandsAre(
                  ElementsAre(Vector2d(1, 1), Vector2d(2, 3)),
                  ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1}))));

  // A var() substitution that fails at computed-value time (IACVT) must NOT fall back to an
  // earlier stylesheet rule or presentation attribute.
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(
      <path d="M 0 0 L 5 5" />
      <style>
        path { --bad: invalid; d: "M 1 1 L 2 3"; }
        path { d: var(--bad); }
      </style>
    )"),
              ComputedSplineIsEmpty());
}

TEST(SVGPathElementTests, PathFunctionInCss) {
  const auto line = [](Vector2d start, Vector2d end) {
    return ComputedSplineIs(PointsAndCommandsAre(
        ElementsAre(start, end),
        ElementsAre(Command{CommandType::MoveTo, 0}, Command{CommandType::LineTo, 1})));
  };
  const auto fromStyle = line(Vector2d(7, 7), Vector2d(9, 9));
  const auto fromAttribute = line(Vector2d(0, 0), Vector2d(5, 5));

  for (const std::string_view style : {
           R"(d: path('M 7 7 L 9 9'))",
           R"(d: 'M 7 7 L 9 9')",
           R"(d: path('M 7 7 L 9 9'); d: path('M 1 1 L 2 2 X'))",
           R"(d: path('M 7 7 L 9 9'); d: path(evenodd, 'M 1 1 L 2 2'))",
           R"(d: 'M 7 7 L 9 9'; d: path())",
           R"(--p: path('M 7 7 L 9 9'); d: var(--p))",
           R"(--p: 'M 7 7 L 9 9'; d: path(var(--p)))",
       }) {
    SCOPED_TRACE(style);
    EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 5 5" style=")" +
                                                            std::string(style) + R"(" />)"),
                fromStyle);
  }
  for (const std::string_view style : {
           R"(d: path('M 1 1 L 2 2 X'))",
           R"(d: path('X'))",
           R"(d: path())",
           R"(d: path('M 1 1 L 2 2', 'M 1 1'))",
       }) {
    SCOPED_TRACE(style);
    EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 5 5" style=")" +
                                                            std::string(style) + R"(" />)"),
                fromAttribute);
  }
  // A failed substitution does not bring the attribute back.
  for (const std::string_view style : {
           R"(d: path(''))",
           R"(d: none)",
           R"(--p: path('M 1 1 L 2 2 X'); d: var(--p))",
           R"(--p: 'M 1 1 L 2 2 X'; d: path(var(--p)))",
       }) {
    SCOPED_TRACE(style);
    EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 5 5" style=")" +
                                                            std::string(style) + R"(" />)"),
                ComputedSplineIsEmpty());
  }
}

// The attribute holds plain path data.
TEST(SVGPathElementTests, PathFunctionInTheAttributeIsInvalid) {
  EXPECT_THAT(
      instantiateSubtreeElementAs<SVGPathElement>(R"svg(<path d="path('M 7 7 L 9 9')" />)svg"),
      ComputedSplineIsEmpty());
  EXPECT_THAT(instantiateSubtreeElementAs<SVGPathElement>(
                  R"svg(<path style="--p: path('M 7 7 L 9 9')" d="var(--p)" />)svg"),
              ComputedSplineIsEmpty());
}

TEST(SVGPathElementTests, PathSegmentAtLength) {
  auto path = instantiateSubtreeElementAs<SVGPathElement>(
      R"(<path d="M 0 0 h 100 v 100 Q 50 50 0 100" pathLength="1"/>)");

  EXPECT_THAT(path->getPathSegmentAtLength(-10), HoldsValue(Optional(0u)));
  EXPECT_THAT(path->getPathSegmentAtLength(0), HoldsValue(Optional(0u)));
  EXPECT_THAT(path->getPathSegmentAtLength(50), HoldsValue(Optional(1u)));
  EXPECT_THAT(path->getPathSegmentAtLength(100), HoldsValue(Optional(1u)));
  EXPECT_THAT(path->getPathSegmentAtLength(150), HoldsValue(Optional(2u)));
  EXPECT_THAT(path->getPathSegmentAtLength(1000), HoldsValue(Optional(3u)));

  path->setD("M 0 0 L 10 0");
  EXPECT_THAT(path->getPathSegmentAtLength(150), HoldsValue(Optional(1u)));

  path->setD("M 3 4");
  EXPECT_THAT(path->getPathSegmentAtLength(10), HoldsValue(Optional(0u)));
}

TEST(SVGPathElementTests, PathSegmentAtLengthWithoutGeometryIsNotAnError) {
  for (const std::string_view source : {"<path/>", "<path d=\"none\"/>", "<path d=\"L 1 1\"/>"}) {
    SCOPED_TRACE(source);
    auto path = instantiateSubtreeElementAs<SVGPathElement>(source);
    EXPECT_THAT(path->getPathSegmentAtLength(0), HoldsValue(Eq(std::nullopt)));
  }
}

TEST(SVGPathElementTests, PathSegmentAtLengthErrors) {
  // The arguments are checked first, so the geometry makes no difference.
  for (const std::string_view source : {"<path/>", "<path d=\"M 0 0 L 10 0\"/>"}) {
    SCOPED_TRACE(source);
    auto path = instantiateSubtreeElementAs<SVGPathElement>(source);
    for (const double distance :
         {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
          -std::numeric_limits<double>::infinity()}) {
      SCOPED_TRACE(distance);
      EXPECT_THAT(path->getPathSegmentAtLength(distance), IsDomError(DomErrorType::TypeError));
    }
  }

  // The length of this line is larger than the largest double.
  auto tooLong = instantiateSubtreeElementAs<SVGPathElement>("<path/>");
  tooLong->setSpline(PathBuilder().moveTo({-1e308, 0}).lineTo({1e308, 0}).build());
  EXPECT_THAT(tooLong->getPathSegmentAtLength(0), IsDomError(DomErrorType::InvalidStateError));
}

TEST(SVGPathElementTests, GetPathDataRawAndNormalized) {
  auto path = instantiateSubtreeElementAs<SVGPathElement>(
      R"(<path d="m 10 20 10 0 h 5 v 5 q 0 10 10 10 z"/>)");
  EXPECT_THAT(path->getPathData(),
              ElementsAre(SVGPathSegment{'m', {10, 20}}, SVGPathSegment{'l', {10, 0}},
                          SVGPathSegment{'h', {5}}, SVGPathSegment{'v', {5}},
                          SVGPathSegment{'q', {0, 10, 10, 10}}, SVGPathSegment{'Z', {}}));

  const std::vector<SVGPathSegment> normalized = path->getPathData({.normalize = true});
  ASSERT_EQ(normalized.size(), 6U);
  EXPECT_EQ(normalized[0], (SVGPathSegment{'M', {10, 20}}));
  EXPECT_EQ(normalized[1], (SVGPathSegment{'L', {20, 20}}));
  EXPECT_EQ(normalized[2], (SVGPathSegment{'L', {25, 20}}));
  EXPECT_EQ(normalized[3], (SVGPathSegment{'L', {25, 25}}));
  EXPECT_EQ(normalized[4].type, 'C');
  ASSERT_EQ(normalized[4].values.size(), 6U);
  EXPECT_DOUBLE_EQ(normalized[4].values[0], 25.0);
  EXPECT_DOUBLE_EQ(normalized[4].values[1], 25.0 + 10.0 * (2.0 / 3.0));
  EXPECT_DOUBLE_EQ(normalized[4].values[2], 35.0 - 10.0 * (2.0 / 3.0));
  EXPECT_DOUBLE_EQ(normalized[4].values[3], 35.0);
  EXPECT_DOUBLE_EQ(normalized[4].values[4], 35.0);
  EXPECT_DOUBLE_EQ(normalized[4].values[5], 35.0);
  EXPECT_EQ(normalized[5], (SVGPathSegment{'Z', {}}));

  auto empty = instantiateSubtreeElementAs<SVGPathElement>("<path/>");
  EXPECT_THAT(empty->getPathData(), testing::IsEmpty());
  EXPECT_THAT(empty->getPathData({.normalize = true}), testing::IsEmpty());

  auto partial = instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 1 2 C 3 4"/>)");
  EXPECT_THAT(partial->getPathData(),
              ElementsAre(SVGPathSegment{'M', {0, 0}}, SVGPathSegment{'L', {1, 2}}));

  auto repeated = instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 10 0 Z Z"/>)");
  EXPECT_THAT(repeated->getPathData({.normalize = true}),
              ElementsAre(SVGPathSegment{'M', {0, 0}}, SVGPathSegment{'L', {10, 0}},
                          SVGPathSegment{'Z', {}}, SVGPathSegment{'Z', {}}));

  auto afterClose =
      instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 L 10 0 Z L 0 10"/>)");
  EXPECT_THAT(afterClose->getPathData({.normalize = true}),
              ElementsAre(SVGPathSegment{'M', {0, 0}}, SVGPathSegment{'L', {10, 0}},
                          SVGPathSegment{'Z', {}}, SVGPathSegment{'L', {0, 10}}));

  auto arc = instantiateSubtreeElementAs<SVGPathElement>(R"(<path d="M 0 0 A 10 10 0 0 1 20 0"/>)");
  const std::vector<SVGPathSegment> normalizedArc = arc->getPathData({.normalize = true});
  ASSERT_GE(normalizedArc.size(), 2U);
  EXPECT_EQ(normalizedArc.front(), (SVGPathSegment{'M', {0, 0}}));
  for (std::size_t i = 1; i < normalizedArc.size(); ++i) {
    EXPECT_EQ(normalizedArc[i].type, 'C');
    EXPECT_EQ(normalizedArc[i].values.size(), 6U);
  }
}

}  // namespace donner::svg
