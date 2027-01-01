#include "donner/svg/renderer/RendererDriver.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/css/Specificity.h"
#include "donner/svg/SVGForeignObjectElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/PreserveAspectRatioComponent.h"
#include "donner/svg/components/filter/ComputedFilterResourceBudget.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterGraph.h"
#include "donner/svg/components/layout/SizedElementComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/shadow/OffscreenShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeSystem.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextSystem.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/core/PreserveAspectRatio.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/SubDocumentWarnings.h"
#include "donner/svg/renderer/tests/MockRendererInterface.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using ::testing::_;
using ::testing::AllOf;
using ::testing::AtLeast;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::Optional;
using ::testing::SizeIs;

namespace donner::svg {

struct RendererFilterPreparationBudgetTestAccess {
  static void store(RendererFilterPreparationBudget& budget,
                    const renderer_detail::RendererFilterImageCacheKey& key,
                    renderer_detail::RendererFilterPreparedImage image) {
    budget.storeCachedImage(key, std::move(image), 4);
  }

  static bool contains(RendererFilterPreparationBudget& budget,
                       const renderer_detail::RendererFilterImageCacheKey& key) {
    return budget.findCachedImage(key).has_value();
  }
};

namespace {

MATCHER_P(Vector2dEq, expected, "matches Vector2d") {
  return arg.x == expected.x && arg.y == expected.y;
}

MATCHER(IsIdentityTransform, "identity transform") {
  const Transform2d identity;
  for (size_t i = 0; i < 6; ++i) {
    if (std::abs(arg.data[i] - identity.data[i]) > 1e-9) {
      return false;
    }
  }
  return true;
}

MATCHER_P(PathCommandsAre, expected, "path commands match") {
  const auto commands = arg.pathOrEmpty().commands();
  if (commands.size() != expected.size()) {
    return false;
  }
  for (size_t i = 0; i < expected.size(); ++i) {
    if (commands[i].verb != expected[i]) {
      return false;
    }
  }
  return arg.fillRule == FillRule::NonZero;
}

MATCHER_P(ClipHasPaths, count, "clip has expected path count") {
  const bool hasExpectedCount = arg.clipPaths.size() == count;
  const bool hasNoMask = !arg.mask.has_value();
  const bool hasNoRect = !arg.clipRect.has_value();
  return hasExpectedCount && hasNoMask && hasNoRect;
}

MATCHER(HasClipRect, "clip contains a rectangle") {
  return arg.clipRect.has_value();
}

MATCHER_P(BoxSizeEq, expected, "box has expected size") {
  return arg.size() == expected;
}

MATCHER_P2(TransformNear, expected, tolerance, "transform near") {
  for (size_t i = 0; i < 6; ++i) {
    if (std::abs(arg.data[i] - expected.data[i]) > tolerance) {
      return false;
    }
  }
  return true;
}

using MockRendererInterface = tests::MockRendererInterface;

class RendererDriverTest : public ::testing::Test {
protected:
  SVGDocument makeDocument(std::string_view svg, Vector2i size = kTestSvgDefaultSize) {
    return instantiateSubtree(svg, parser::SVGParser::Options(), size);
  }

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver{renderer};
};

TEST_F(RendererDriverTest, DrawResolvesStrokeAndDashesAgainstComputedLineHeight) {
  SVGDocument document = makeDocument(R"svg(
    <path d="M0 30H100" style="font-size:10px;line-height:30px;fill:none;stroke:black;
          stroke-width:calc(1lh + 1px);stroke-dasharray:1lh 2px;stroke-dashoffset:0.5lh" />
  )svg");
  EXPECT_CALL(renderer, drawPath(_, _)).WillOnce([](const PathShape&, const StrokeParams& stroke) {
    EXPECT_DOUBLE_EQ(stroke.strokeWidth, 31.0);
    EXPECT_THAT(stroke.dashArray, testing::ElementsAre(30.0, 2.0));
    EXPECT_DOUBLE_EQ(stroke.dashOffset, 15.0);
  });
  driver.draw(document);
}

/// Attributes of a dashed path whose author path length gives distances that overflow.
struct ExtremePathLengthCase {
  std::string attributes;
};

std::ostream& operator<<(std::ostream& os, const ExtremePathLengthCase& testCase) {
  return os << testCase.attributes;
}

TEST_F(RendererDriverTest, DashesStayFiniteForExtremeAuthorPathLengths) {
  const std::vector<ExtremePathLengthCase> cases = {
      // The length of this path is not finite itself.
      {R"(d="M0 0H1e300" pathLength="1e-15" stroke-dasharray="1 1")"},
      // The length of these paths is finite, but the scaled dashes are not.
      {R"(d="M0 0H1e150" pathLength="1e-300" stroke-dasharray="1 1")"},
      {R"(d="M0 0H1e150" pathLength="1e-300" stroke-dasharray="0 1" stroke-dashoffset="1")"},
      {R"(d="M0 0H1e150" pathLength="1e-15" stroke-dasharray="1 1e200")"},
      {R"(d="M0 0H1e150" pathLength="1e-15" stroke-dasharray="0 1" stroke-dashoffset="1e200")"},
      {R"svg(d="M0 0H1e150" pathLength="1e-15" stroke-dasharray="1 1e200")svg"
       R"svg( transform="scale(2 3)" vector-effect="non-scaling-stroke")svg"},
      {R"(d="M0 0H1e150" pathLength="0" stroke-dasharray="0 1")"},
      {R"(d="M0 0H1e150" pathLength="0" stroke-dasharray="10% 1" stroke-dashoffset="1%")"},
  };
  for (const ExtremePathLengthCase& testCase : cases) {
    SCOPED_TRACE(testCase);
    SVGDocument document =
        makeDocument("<path fill=\"none\" stroke=\"black\" " + testCase.attributes + "/>");
    EXPECT_CALL(renderer, drawPath(_, _))
        .Times(AtLeast(1))
        .WillRepeatedly([](const PathShape&, const StrokeParams& stroke) {
          EXPECT_THAT(stroke.dashArray,
                      testing::Each(testing::ResultOf(
                          [](double dash) { return std::isfinite(dash); }, testing::IsTrue())));
          EXPECT_THAT(stroke.dashOffset,
                      testing::ResultOf([](double offset) { return std::isfinite(offset); },
                                        testing::IsTrue()));
        });
    driver.draw(document);
    testing::Mock::VerifyAndClearExpectations(&renderer);
  }
}

TEST_F(RendererDriverTest, MiterRangeBoundsIncludeTheTip) {
  auto document = makeDocument(R"svg(
    <path id="stroke" d="M20 36 L32 20 L44 36" fill="none" stroke="green"
          stroke-width="10" stroke-linejoin="miter" stroke-miterlimit="1.7"/>
  )svg",
                               Vector2i(64, 64));
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  const auto element = document.querySelector("#stroke");
  ASSERT_THAT(element, testing::Ne(std::nullopt));
  const Entity entity = element->entityHandle().entity();
  const auto bounds = driver.computeEntityRangeBounds(
      document.registry(), entity, entity, RenderViewport{.size = Vector2d(64, 64)}, Transform2d());
  ASSERT_THAT(bounds, testing::Ne(std::nullopt));
  EXPECT_LE(bounds->topLeft.y, 20.0 - 25.0 / 3.0);
}

// Stroke bounds follow the stroke the renderer resolved, not the specified value: a reference
// to a missing paint server without a fallback paints nothing, so it widens no bounds, while a
// fallback color still strokes.
TEST_F(RendererDriverTest, RangeBoundsFollowTheResolvedStroke) {
  auto document = makeDocument(R"svg(
    <rect id="missing" x="10" y="10" width="20" height="20" fill="green"
          stroke="url(#absent)" stroke-width="8"/>
    <rect id="fallback" x="10" y="10" width="20" height="20" fill="green"
          stroke="url(#absent) blue" stroke-width="8"/>
  )svg",
                               Vector2i(64, 64));
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  const auto boundsOf = [&](const char* selector) {
    const auto element = document.querySelector(selector);
    EXPECT_THAT(element, testing::Ne(std::nullopt));
    const Entity entity = element->entityHandle().entity();
    return driver.computeEntityRangeBounds(document.registry(), entity, entity,
                                           RenderViewport{.size = Vector2d(64, 64)}, Transform2d());
  };
  EXPECT_THAT(boundsOf("#missing"),
              testing::Optional(testing::Eq(Box2d(Vector2d(10, 10), Vector2d(30, 30)))));
  const auto fallback = boundsOf("#fallback");
  ASSERT_THAT(fallback, testing::Ne(std::nullopt));
  EXPECT_LE(fallback->topLeft.x, 6.0);
  EXPECT_GE(fallback->bottomRight.y, 34.0);
}

// A foreignObject paints none of its own content and none of its children, so it adds nothing to
// the painted bounds of a range, which stay those of the shapes around it.
TEST_F(RendererDriverTest, ForeignObjectAddsNoPaintedBounds) {
  auto document = makeDocument(R"svg(
    <g id="group" opacity="0.5">
      <rect x="4" y="4" width="8" height="8" fill="green"/>
      <foreignObject id="foreign" x="40" y="40" width="20" height="20">
        <rect width="64" height="64" fill="red"/>
      </foreignObject>
    </g>
  )svg",
                               Vector2i(64, 64));
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  const auto group = document.querySelector("#group");
  const auto foreign = document.querySelector("#foreign");
  ASSERT_THAT(group, testing::Ne(std::nullopt));
  ASSERT_THAT(foreign, testing::Ne(std::nullopt));
  const auto bounds = driver.computeEntityRangeBounds(
      document.registry(), group->entityHandle().entity(), foreign->entityHandle().entity(),
      RenderViewport{.size = Vector2d(64, 64)}, Transform2d());
  EXPECT_THAT(bounds, testing::Optional(testing::Eq(Box2d(Vector2d(4, 4), Vector2d(12, 12)))));
}

// A foreignObject with a bound frame paints its whole rectangle, under its own transform, so a
// translucent range around it is bounded to include the frame rather than clip it away. The
// children stay out of the bounds.
TEST_F(RendererDriverTest, ForeignObjectWithFrameAddsItsRectangleToPaintedBounds) {
  auto document = makeDocument(R"svg(
    <g id="group" opacity="0.5">
      <rect x="4" y="4" width="8" height="8" fill="green"/>
      <foreignObject id="foreign" x="20" y="30" width="20" height="10"
                     transform="translate(5 2)">
        <rect width="64" height="64" fill="red"/>
      </foreignObject>
    </g>
  )svg",
                               Vector2i(64, 64));
  const auto group = document.querySelector("#group");
  const auto foreign = document.querySelector("#foreign");
  ASSERT_THAT(group, testing::Ne(std::nullopt));
  ASSERT_THAT(foreign, testing::Ne(std::nullopt));
  RendererBitmap frame;
  frame.dimensions = Vector2i(2, 2);
  frame.rowBytes = 8;
  frame.pixels.assign(16, 255);
  ASSERT_THAT(
      foreign->cast<SVGForeignObjectElement>().setRenderTarget(RendererImage(std::move(frame))),
      testing::IsTrue());
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  const auto bounds = driver.computeEntityRangeBounds(
      document.registry(), group->entityHandle().entity(), foreign->entityHandle().entity(),
      RenderViewport{.size = Vector2d(64, 64)}, Transform2d());
  EXPECT_THAT(bounds, testing::Optional(testing::Eq(Box2d(Vector2d(4, 4), Vector2d(45, 42)))));
}

TEST_F(RendererDriverTest, ScaleInvariantRangeBoundsClampsAtRangeEnd) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  auto document = makeDocument(R"svg(
    <defs>
      <clipPath id="clip">
        <rect x="6" y="6" width="20" height="20"/>
      </clipPath>
      <filter id="blur">
        <feGaussianBlur stdDeviation="2"/>
      </filter>
    </defs>
    <g id="group" clip-path="url(#clip)">
      <rect id="child1" x="4" y="4" width="12" height="12" fill="green"/>
      <rect id="child2" x="10" y="10" width="40" height="40" fill="red" filter="url(#blur)"/>
    </g>
    <g id="hidden" display="none">
      <rect id="hiddenChild" x="0" y="0" width="30" height="30" fill="blue"/>
    </g>
    <rect id="after" x="20" y="20" width="8" height="8" fill="green"/>
  )svg",
                               Vector2i(64, 64));
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);

  const auto entityFor = [&](const char* selector) {
    const auto element = document.querySelector(selector);
    EXPECT_THAT(element, testing::Ne(std::nullopt)) << selector;
    return element->entityHandle().entity();
  };
  const Entity group = entityFor("#group");
  const Entity child1 = entityFor("#child1");
  const Entity child2 = entityFor("#child2");
  const Entity after = entityFor("#after");

  // Single-container range [group, group] must not descend into child1 or child2.
  bool unknown = true;
  EXPECT_THAT(
      RendererDriver::ComputeScaleInvariantRangeBounds(document.registry(), group, group, unknown),
      testing::Eq(std::nullopt));
  EXPECT_THAT(unknown, testing::IsFalse());

  // Partial container range [group, child1] bounds child1 clipped by group without visiting child2.
  unknown = true;
  EXPECT_THAT(
      RendererDriver::ComputeScaleInvariantRangeBounds(document.registry(), group, child1, unknown),
      testing::Optional(testing::Eq(Box2d(Vector2d(6, 6), Vector2d(16, 16)))));
  EXPECT_THAT(unknown, testing::IsFalse());

  // Full container range [group, child2] includes child2's filter and reports unknown.
  unknown = false;
  EXPECT_THAT(
      RendererDriver::ComputeScaleInvariantRangeBounds(document.registry(), group, child2, unknown),
      testing::Eq(std::nullopt));
  EXPECT_THAT(unknown, testing::IsTrue());

  // Range [child1, after] spanning past child2 also sees child2's filter, whereas [after, after]
  // bounds only the trailing sibling.
  unknown = false;
  EXPECT_THAT(
      RendererDriver::ComputeScaleInvariantRangeBounds(document.registry(), child1, after, unknown),
      testing::Eq(std::nullopt));
  EXPECT_THAT(unknown, testing::IsTrue());

  unknown = true;
  EXPECT_THAT(
      RendererDriver::ComputeScaleInvariantRangeBounds(document.registry(), after, after, unknown),
      testing::Optional(testing::Eq(Box2d(Vector2d(20, 20), Vector2d(28, 28)))));
  EXPECT_THAT(unknown, testing::IsFalse());
}

TEST_F(RendererDriverTest, CssPolygonWindingIsIndependentOfElementClipRule) {
  SVGDocument document = makeDocument(R"svg(
    <g clip-rule="evenodd" clip-path="polygon(nonzero, 8px 8px, 56px 8px, 56px 56px,
        8px 56px, 8px 8px, 56px 8px, 56px 56px, 8px 56px) view-box">
      <rect width="64" height="64" fill="red"/>
    </g>
  )svg",
                                      Vector2i(64, 64));
  EXPECT_CALL(renderer, pushClip(_)).WillOnce([](const ResolvedClip& clip) {
    ASSERT_THAT(clip.clipPaths, SizeIs(1));
    EXPECT_THAT(clip.clipPaths.front().fillRule, Eq(FillRule::NonZero));
    EXPECT_THAT(clip.clipPaths.front().path.commands(), testing::Not(testing::IsEmpty()));
  });
  driver.draw(document);
}

TEST_F(RendererDriverTest, BeginsAndEndsFrameAroundTraversal) {
  SVGDocument document = makeDocument(R"svg(
    <rect width="8" height="6" fill="red" />
  )svg");

  RendererBitmap snapshot;
  snapshot.dimensions = Vector2i(16, 16);
  snapshot.rowBytes = snapshot.dimensions.x * 4;
  snapshot.pixels.resize(snapshot.rowBytes * snapshot.dimensions.y, 255);

  const std::array<Path::Verb, 5> rectCommands = {Path::Verb::MoveTo, Path::Verb::LineTo,
                                                  Path::Verb::LineTo, Path::Verb::LineTo,
                                                  Path::Verb::ClosePath};

  const auto viewportSizeMatcher = Field(&RenderViewport::size, Vector2dEq(Vector2d(16, 16)));

  EXPECT_CALL(renderer, beginFrame(viewportSizeMatcher)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(PathCommandsAre(rectCommands), _)).Times(AtLeast(1));

  EXPECT_CALL(renderer, takeSnapshot()).WillOnce(testing::Return(snapshot));

  driver.draw(document);

  const RendererBitmap bitmap = driver.takeSnapshot();
  EXPECT_FALSE(bitmap.empty());
  EXPECT_THAT(bitmap.dimensions, Eq(Vector2i(16, 16)));
}

/// `PathShape` borrows the geometry it draws. Copying it instead would allocate twice per
/// drawable per frame, which is pure waste on a steady frame where nothing changed, so pin
/// the pointer identity: each drawn path must be the spline of the entity that same
/// `PathShape` names in `sourceEntity`.
///
/// Checking correspondence rather than "is one of the live splines" matters, because the
/// weaker check would still pass if the driver handed every draw the same wrong (but live)
/// component. That is exactly the failure mode an erase-during-traversal would produce.
TEST_F(RendererDriverTest, DrawPathBorrowsTheEntitySplineInsteadOfCopyingIt) {
  SVGDocument document = makeDocument(R"svg(
    <rect width="8" height="6" fill="red" />
    <circle cx="4" cy="4" r="2" fill="blue" />
  )svg");

  std::vector<std::pair<Entity, const Path*>> drawnPaths;
  EXPECT_CALL(renderer, drawPath(_, _))
      .WillRepeatedly([&drawnPaths](const PathShape& path, const StrokeParams&) {
        drawnPaths.emplace_back(path.sourceEntity.entity(), path.path);
      });

  driver.draw(document);

  ASSERT_FALSE(drawnPaths.empty());

  Registry& registry = document.registry();
  for (const auto& [sourceEntity, drawn] : drawnPaths) {
    // Compared with `!=` rather than ASSERT_NE: gtest's comparison helper would instantiate
    // its printer over `entt::null_t`, which does not survive template instantiation here.
    ASSERT_TRUE(sourceEntity != entt::null)
        << "the driver should always name the entity a shape draw came from";
    const auto* computedPath = registry.try_get<components::ComputedPathComponent>(sourceEntity);
    ASSERT_NE(computedPath, nullptr)
        << "sourceEntity should still own the ComputedPathComponent the draw was built from";
    EXPECT_EQ(drawn, &computedPath->spline)
        << "drawPath must borrow the source entity's own spline; a different address means "
           "the driver copied the geometry, and a different entity's address means the "
           "borrow was repointed";
  }
}

TEST_F(RendererDriverTest, ConcurrentDomDrawReplaysBackendCallbacksOutsideWriteAccess) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SVGDocument document = makeDocument(R"svg(
    <rect width="8" height="6" fill="red" />
  )svg");
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  const std::uint64_t initialRevision = document.handle()->revision();

  EXPECT_CALL(renderer, beginFrame(_)).WillOnce([&document](const RenderViewport&) {
    EXPECT_FALSE(document.handle()->currentThreadHasWriteAccess());
  });
  EXPECT_CALL(renderer, endFrame()).Times(1);

  driver.draw(document);

  EXPECT_FALSE(document.handle()->currentThreadHasWriteAccess());
  EXPECT_EQ(document.handle()->revision(), initialRevision);
}

TEST_F(RendererDriverTest, NonFiniteViewportDoesNotCastBeforeBackendValidation) {
  SVGDocument document = makeDocument(R"svg(
    <rect width="8" height="6" fill="red" />
  )svg");
  RenderViewport viewport;
  viewport.size = Vector2d(std::numeric_limits<double>::infinity(), 16.0);
  viewport.devicePixelRatio = 1.0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  driver.draw(document, viewport, Transform2d());
}

TEST_F(RendererDriverTest, EmitsClipPathsWhenPresent) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <clipPath id="clip">
        <rect x="1" y="2" width="4" height="4" />
      </clipPath>
    </defs>
    <g clip-path="url(#clip)">
      <rect x="0" y="0" width="6" height="6" />
    </g>
  )svg",
                                      Vector2i(8, 8));

  const bool hasClipComponents =
      !document.registry().view<components::ComputedClipPathsComponent>().empty();

  int clipPushCount = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushClip(_))
      .Times(::testing::AnyNumber())
      .WillRepeatedly([&](const ResolvedClip& clip) {
        if (!clip.empty()) {
          ++clipPushCount;
        }
      });
  EXPECT_CALL(renderer, popClip()).Times(::testing::AnyNumber());

  driver.draw(document);
  if (hasClipComponents) {
    EXPECT_GE(clipPushCount, 1);
  }
}

TEST_F(RendererDriverTest, NestedClipPathChainRendersNormallyAndOverBudgetFailsClosed) {
  auto makeChainBody = [](std::size_t depth) {
    std::string body =
        R"svg(<defs><clipPath id="c0"><rect x="1" y="1" width="6" height="6"/></clipPath>)svg";
    for (std::size_t i = 1; i < depth; ++i) {
      body += "<clipPath id=\"c" + std::to_string(i) + "\" clip-path=\"url(#c" +
              std::to_string(i - 1) +
              ")\"><rect x=\"1\" y=\"1\" width=\"6\" height=\"6\"/></clipPath>";
    }
    body +=
        "</defs><rect x=\"0\" y=\"0\" width=\"8\" height=\"8\" fill=\"green\" clip-path=\"url(#c" +
        std::to_string(depth - 1) + ")\"/>";
    return body;
  };

  {
    SVGDocument document = makeDocument(makeChainBody(4), Vector2i(8, 8));
    std::vector<ResolvedClip> pushedClips;
    EXPECT_CALL(renderer, beginFrame(_)).Times(1);
    EXPECT_CALL(renderer, endFrame()).Times(1);
    EXPECT_CALL(renderer, pushClip(_)).WillRepeatedly([&](const ResolvedClip& clip) {
      if (!clip.clipPaths.empty()) {
        pushedClips.push_back(clip);
      }
    });
    EXPECT_CALL(renderer, popClip()).Times(::testing::AnyNumber());

    driver.draw(document);
    ASSERT_THAT(pushedClips, SizeIs(1));
    EXPECT_GT(pushedClips.front().clipPaths.size(), 1u);
    EXPECT_FALSE(pushedClips.front().clipPaths.front().path.empty());
  }

  {
    SVGDocument document = makeDocument(makeChainBody(70), Vector2i(8, 8));
    std::vector<ResolvedClip> pushedClips;
    EXPECT_CALL(renderer, beginFrame(_)).Times(1);
    EXPECT_CALL(renderer, endFrame()).Times(1);
    EXPECT_CALL(renderer, pushClip(_)).WillRepeatedly([&](const ResolvedClip& clip) {
      if (!clip.clipPaths.empty()) {
        pushedClips.push_back(clip);
      }
    });
    EXPECT_CALL(renderer, popClip()).Times(::testing::AnyNumber());

    driver.draw(document);
    ASSERT_THAT(pushedClips, SizeIs(1));
    ASSERT_THAT(pushedClips.front().clipPaths, SizeIs(1));
    EXPECT_TRUE(pushedClips.front().clipPaths.front().path.empty());
  }
}

TEST_F(RendererDriverTest, ClipGeometryAdmissionStopsBeforeCopyingTheFirstOverCapShape) {
  constexpr std::size_t kMaximumClipShapes = RendererDriver::kMaximumClipGeometryPaths;
  const auto makeManyShapeClipDocument = [&](std::size_t shapeCount) {
    std::string svg = R"svg(<defs><clipPath id="clip">)svg";
    for (std::size_t i = 0; i < shapeCount; ++i) {
      svg += R"svg(<path d="M0 0L1 1"/>)svg";
    }
    svg += R"svg(</clipPath></defs><rect width="1" height="1" clip-path="url(#clip)"/>)svg";
    return makeDocument(svg, Vector2i(1, 1));
  };

  SVGDocument exactDocument = makeManyShapeClipDocument(kMaximumClipShapes);
  SVGDocument overDocument = makeManyShapeClipDocument(kMaximumClipShapes + 1u);

  EXPECT_CALL(renderer, pushClip(_))
      .WillOnce([=](const ResolvedClip& clip) {
        EXPECT_THAT(clip.clipPaths, SizeIs(kMaximumClipShapes));
      })
      .WillOnce([](const ResolvedClip& clip) {
        ASSERT_THAT(clip.clipPaths, SizeIs(1));
        EXPECT_TRUE(clip.clipPaths.front().path.empty());
      });

  driver.draw(exactDocument);
  driver.draw(overDocument);
}

TEST_F(RendererDriverTest, ClipGeometryAdmissionAggregatesAcrossTheTraversal) {
  constexpr std::size_t kMaximumClipShapes = RendererDriver::kMaximumClipGeometryPaths;
  std::string svg = R"svg(<defs><clipPath id="exact">)svg";
  for (std::size_t i = 0; i < kMaximumClipShapes; ++i) {
    svg += R"svg(<path d="M0 0L1 1"/>)svg";
  }
  svg += R"svg(</clipPath><clipPath id="extra"><path d="M0 0L1 1"/></clipPath></defs>
              <rect width="1" height="1" clip-path="url(#exact)"/>
              <rect width="1" height="1" clip-path="url(#extra)"/>)svg";
  SVGDocument document = makeDocument(svg, Vector2i(1, 1));

  EXPECT_CALL(renderer, pushClip(_))
      .WillOnce([=](const ResolvedClip& clip) {
        EXPECT_THAT(clip.clipPaths, SizeIs(kMaximumClipShapes));
      })
      .WillOnce([](const ResolvedClip& clip) {
        ASSERT_THAT(clip.clipPaths, SizeIs(1));
        EXPECT_TRUE(clip.clipPaths.front().path.empty());
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, ClipGeometryAdmissionPersistsAcrossCurrentFrameSubTraversals) {
  constexpr std::size_t kMaximumClipShapes = RendererDriver::kMaximumClipGeometryPaths;
  std::string svg = R"svg(<defs><clipPath id="exact">)svg";
  for (std::size_t i = 0; i < kMaximumClipShapes; ++i) {
    svg += R"svg(<path d="M0 0L1 1"/>)svg";
  }
  svg += R"svg(</clipPath><clipPath id="extra"><path d="M0 0L1 1"/></clipPath></defs>
              <rect width="1" height="1" clip-path="url(#exact)"/>
              <rect width="1" height="1" clip-path="url(#extra)"/>)svg";
  SVGDocument document = makeDocument(svg, Vector2i(1, 1));

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  ASSERT_FALSE(warnings.hasWarnings());

  Entity exactEntity = entt::null;
  Entity extraEntity = entt::null;
  Registry& registry = document.registry();
  for (auto view = registry.view<components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    const auto* clipPaths =
        instance.styleHandle(registry).try_get<components::ComputedClipPathsComponent>();
    if (clipPaths == nullptr) {
      continue;
    }
    if (clipPaths->flattenedCount() == kMaximumClipShapes) {
      exactEntity = entity;
    } else if (clipPaths->flattenedCount() == 1u) {
      extraEntity = entity;
    }
  }
  ASSERT_TRUE(exactEntity != entt::null);
  ASSERT_TRUE(extraEntity != entt::null);

  EXPECT_CALL(renderer, pushClip(_))
      .WillOnce([=](const ResolvedClip& clip) {
        EXPECT_THAT(clip.clipPaths, SizeIs(kMaximumClipShapes));
      })
      .WillOnce([](const ResolvedClip& clip) {
        ASSERT_THAT(clip.clipPaths, SizeIs(1));
        EXPECT_TRUE(clip.clipPaths.front().path.empty());
      });

  const RenderViewport viewport{.size = Vector2d(1.0, 1.0), .devicePixelRatio = 1.0};
  driver.drawEntityRangeIntoCurrentFrame(registry, exactEntity, exactEntity, viewport,
                                         Transform2d());
  driver.drawEntityRangeIntoCurrentFrame(registry, extraEntity, extraEntity, viewport,
                                         Transform2d());
}

TEST_F(RendererDriverTest, RepeatedOverCapClipStopsPreflightAfterFirstRejection) {
  constexpr std::size_t kMaximumClipShapes = RendererDriver::kMaximumClipGeometryPaths;
  std::string svg = R"svg(<defs><clipPath id="over">)svg";
  for (std::size_t i = 0; i < kMaximumClipShapes + 1u; ++i) {
    svg += R"svg(<path d="M0 0L1 1"/>)svg";
  }
  svg += R"svg(</clipPath></defs>
              <rect width="1" height="1" clip-path="url(#over)"/>
              <rect width="1" height="1" clip-path="url(#over)"/>)svg";
  SVGDocument document = makeDocument(svg, Vector2i(1, 1));
  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);

  EXPECT_CALL(renderer, pushClip(_)).Times(2).WillRepeatedly([](const ResolvedClip& clip) {
    ASSERT_THAT(clip.clipPaths, SizeIs(1));
    EXPECT_TRUE(clip.clipPaths.front().path.empty());
  });

  boundedDriver.draw(document);

  EXPECT_TRUE(stats.clipGeometryCopyRejected);
  EXPECT_EQ(stats.clipGeometryPathsPreflighted, kMaximumClipShapes + 1u);
}

TEST_F(RendererDriverTest, SharedFilterBudgetStillResetsClipDiagnosticsPerDriverFrame) {
  RendererFilterPreparationBudget sharedFilterBudget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&sharedFilterBudget));

  constexpr std::size_t kMaximumClipShapes = RendererDriver::kMaximumClipGeometryPaths;
  std::string overSvg = R"svg(<defs><clipPath id="over">)svg";
  for (std::size_t i = 0; i < kMaximumClipShapes + 1u; ++i) {
    overSvg += R"svg(<path d="M0 0L1 1"/>)svg";
  }
  overSvg += R"svg(</clipPath></defs><rect width="1" height="1" clip-path="url(#over)"/>)svg";
  SVGDocument overDocument = makeDocument(overSvg, Vector2i(1, 1));
  SVGDocument cleanDocument = makeDocument(R"svg(<rect width="1" height="1"/>)svg", Vector2i(1, 1));

  RendererDriver::SecurityStats stats;
  RendererDriver overDriver(renderer, /*verbose=*/false, &stats);
  RendererDriver cleanDriver(renderer, /*verbose=*/false, &stats);
  overDriver.draw(overDocument);
  ASSERT_TRUE(stats.clipGeometryCopyRejected);
  ASSERT_EQ(stats.clipGeometryPathsPreflighted, kMaximumClipShapes + 1u);

  cleanDriver.draw(cleanDocument);
  EXPECT_FALSE(stats.clipGeometryCopyRejected);
  EXPECT_EQ(stats.clipGeometryPathsPreflighted, 0u);
}

TEST_F(RendererDriverTest, EmitsTextDrawCallsForSolidFill) {
  SVGDocument document = makeDocument(R"svg(
    <text x="2" y="3" fill="#00FF00">hi</text>
  )svg",
                                      Vector2i(12, 12));

  auto installTextFixture = [&]() {
    Entity textEntity = document.registry().create();
    auto& textInstance =
        document.registry().emplace<components::RenderingInstanceComponent>(textEntity);
    textInstance.dataEntity = textEntity;
    textInstance.worldFromEntityTransform = Transform2d();
    textInstance.resolvedFill = PaintServer::Solid(css::Color(css::RGBA::RGB(0, 255, 0)));

    const Vector2i canvasSize = document.canvasSize();
    document.registry().emplace<components::ComputedViewBoxComponent>(
        textEntity, Box2d(Vector2d(), Vector2d(static_cast<double>(canvasSize.x),
                                               static_cast<double>(canvasSize.y))));

    components::ComputedStyleComponent style;
    PropertyRegistry properties;
    const css::Specificity inlineSpecificity = css::Specificity::FromABC(1, 0, 0);
    properties.opacity.set(1.0, inlineSpecificity);
    properties.color.set(css::Color(css::RGBA(0, 0, 0, 255)), inlineSpecificity);
    properties.strokeOpacity.set(1.0, inlineSpecificity);
    properties.fontFamily.set(SmallVector<RcString, 1>{RcString("sans-serif")}, inlineSpecificity);
    properties.fontSize.set(Lengthd(12, Lengthd::Unit::None), inlineSpecificity);
    style.style = std::make_shared<components::ComputedStyle>(properties);
    document.registry().emplace<components::ComputedStyleComponent>(textEntity, style);

    components::ComputedTextComponent text;
    components::ComputedTextComponent::TextSpan span;
    span.text = RcString("hi");
    span.start = 0;
    span.end = 2;
    span.xList.push_back(Lengthd(2, Lengthd::Unit::None));
    span.yList.push_back(Lengthd(3, Lengthd::Unit::None));
    span.startsNewChunk = true;
    text.spans.push_back(std::move(span));
    document.registry().emplace<components::ComputedTextComponent>(textEntity, text);
  };
  installTextFixture();

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(
      renderer,
      drawText(_, _, Field(&TextParams::fillColor, Eq(css::Color(css::RGBA(0, 255, 0, 255))))))
      .Times(AtLeast(1));

  driver.draw(document);
}

TEST_F(RendererDriverTest, ResolvesSpanStrokeAndDecorationPaintFromTextStyle) {
  SVGDocument document = makeDocument(R"svg(
    <g fill="red" stroke="red" stroke-width="1" text-decoration="line-through">
      <text x="50" y="100" fill="rgb(255,255,0)" stroke="rgb(0,128,0)"
            font-family="sans-serif" font-size="48">
        <tspan fill="rgb(0,0,255)" stroke="rgb(128,128,128)">Text</tspan>
      </text>
    </g>
  )svg",
                                      Vector2i(200, 200));

  auto expectSolidColor = [](const components::ResolvedPaintServer& paint,
                             const css::RGBA& expected) {
    const auto* solid = std::get_if<PaintServer::Solid>(&paint);
    ASSERT_NE(solid, nullptr);
    EXPECT_EQ(solid->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f), expected);
  };

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        const auto spanIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) ==
                     "Text";
            });

        ASSERT_NE(spanIt, text.spans.end());
        EXPECT_EQ(spanIt->textDecoration, TextDecoration::LineThrough);
        expectSolidColor(spanIt->resolvedStroke, css::RGBA(128, 128, 128, 255));
        ASSERT_THAT(spanIt->decorations, testing::NotNull());
        ASSERT_EQ(spanIt->decorations->origins().size(), 1u);
        expectSolidColor(spanIt->decorations->origins()[0].fill, css::RGBA(255, 255, 0, 255));
        expectSolidColor(spanIt->decorations->origins()[0].stroke, css::RGBA(0, 128, 0, 255));
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, FirstLetterPseudoDecorationUsesPseudoPaintAndFont) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { fill: black; font-size: 12px; }
      text::first-letter { fill: red; font-size: 36px; text-decoration: underline; }
    </style>
    <text x="10" y="50">Abc</text>
  )svg",
                                      Vector2i(200, 100));

  auto expectSolidColor = [](const components::ResolvedPaintServer& paint,
                             const css::RGBA& expected) {
    const auto* solid = std::get_if<PaintServer::Solid>(&paint);
    ASSERT_THAT(solid, testing::NotNull());
    EXPECT_THAT(solid->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f), Eq(expected));
  };

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        const auto firstIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "A";
            });
        ASSERT_NE(firstIt, text.spans.end());
        EXPECT_THAT(firstIt->textDecoration, Eq(TextDecoration::Underline));
        ASSERT_THAT(firstIt->decorations, testing::NotNull());
        ASSERT_THAT(firstIt->decorations->origins(), SizeIs(1));
        const auto& origin = firstIt->decorations->origins()[0];
        EXPECT_THAT(origin.lines, Eq(TextDecoration::Underline));
        expectSolidColor(origin.fill, css::RGBA(255, 0, 0, 255));
        ASSERT_THAT(origin.font, testing::Optional(testing::_));
        EXPECT_FLOAT_EQ(origin.font->usedSizePx, 36.0f);
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, FirstLetterBlinkAddsNoDecoration) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>text::first-letter { text-decoration: blink; }</style>
    <text x="10" y="50">Abc</text>
  )svg",
                                      Vector2i(200, 100));

  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        ASSERT_THAT(text.spans, testing::Not(testing::IsEmpty()));
        EXPECT_THAT(text.spans[0].decorations, testing::IsNull());
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, FirstLineAndFirstLetterKeepSeparateDecorationOrigins) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { fill: black; font-size: 12px; }
      text::first-line { fill: blue; font-size: 20px; text-decoration: underline; }
      text::first-letter { fill: red; font-size: 36px; text-decoration: overline; }
    </style>
    <text x="10" y="50">Abc</text>
  )svg",
                                      Vector2i(200, 100));

  auto expectSolidColor = [](const components::ResolvedPaintServer& paint,
                             const css::RGBA& expected) {
    const auto* solid = std::get_if<PaintServer::Solid>(&paint);
    ASSERT_THAT(solid, testing::NotNull());
    EXPECT_THAT(solid->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f), Eq(expected));
  };

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        const auto firstIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "A";
            });
        const auto restIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "bc";
            });
        ASSERT_NE(firstIt, text.spans.end());
        ASSERT_NE(restIt, text.spans.end());

        EXPECT_THAT(firstIt->textDecoration,
                    Eq(TextDecoration::Underline | TextDecoration::Overline));
        ASSERT_THAT(firstIt->decorations, testing::NotNull());
        ASSERT_THAT(firstIt->decorations->origins(), SizeIs(2));
        const auto& lineOrigin = firstIt->decorations->origins()[0];
        EXPECT_THAT(lineOrigin.lines, Eq(TextDecoration::Underline));
        expectSolidColor(lineOrigin.fill, css::RGBA(0, 0, 255, 255));
        ASSERT_THAT(lineOrigin.font, testing::Optional(testing::_));
        EXPECT_FLOAT_EQ(lineOrigin.font->usedSizePx, 20.0f);

        const auto& letterOrigin = firstIt->decorations->origins()[1];
        EXPECT_THAT(letterOrigin.lines, Eq(TextDecoration::Overline));
        expectSolidColor(letterOrigin.fill, css::RGBA(255, 0, 0, 255));
        ASSERT_THAT(letterOrigin.font, testing::Optional(testing::_));
        EXPECT_FLOAT_EQ(letterOrigin.font->usedSizePx, 36.0f);

        EXPECT_THAT(restIt->textDecoration, Eq(TextDecoration::Underline));
        ASSERT_THAT(restIt->decorations, testing::NotNull());
        ASSERT_THAT(restIt->decorations->origins(), SizeIs(1));
        expectSolidColor(restIt->decorations->origins()[0].fill, css::RGBA(0, 0, 255, 255));
        ASSERT_THAT(restIt->decorations->origins()[0].font, testing::Optional(testing::_));
        EXPECT_FLOAT_EQ(restIt->decorations->origins()[0].font->usedSizePx, 20.0f);
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, FirstLineDecorationPreservedAcrossNestedTspan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { fill: black; font-size: 12px; }
      text::first-line { fill: blue; font-size: 20px; text-decoration: underline; }
      text::first-letter { fill: red; font-size: 36px; text-decoration: overline; }
    </style>
    <text x="10" y="50"><tspan fill="green">Abc</tspan></text>
  )svg",
                                      Vector2i(200, 100));

  auto expectSolidColor = [](const components::ResolvedPaintServer& paint,
                             const css::RGBA& expected) {
    const auto* solid = std::get_if<PaintServer::Solid>(&paint);
    ASSERT_THAT(solid, testing::NotNull());
    EXPECT_THAT(solid->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f), Eq(expected));
  };

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        const auto firstIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "A";
            });
        const auto restIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "bc";
            });
        ASSERT_NE(firstIt, text.spans.end());
        ASSERT_NE(restIt, text.spans.end());

        EXPECT_THAT(firstIt->textDecoration,
                    Eq(TextDecoration::Underline | TextDecoration::Overline));
        ASSERT_THAT(firstIt->decorations, testing::NotNull());
        ASSERT_THAT(firstIt->decorations->origins(), SizeIs(2));
        expectSolidColor(firstIt->decorations->origins()[0].fill, css::RGBA(0, 0, 255, 255));
        expectSolidColor(firstIt->decorations->origins()[1].fill, css::RGBA(255, 0, 0, 255));

        EXPECT_THAT(restIt->textDecoration, Eq(TextDecoration::Underline));
        ASSERT_THAT(restIt->decorations, testing::NotNull());
        ASSERT_THAT(restIt->decorations->origins(), SizeIs(1));
        EXPECT_THAT(restIt->decorations->origins()[0].lines, Eq(TextDecoration::Underline));
        expectSolidColor(restIt->decorations->origins()[0].fill, css::RGBA(0, 0, 255, 255));
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, IncrementalStylesheetEditUpdatesFirstLetterPseudoStyle) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style id="s">
      text { fill: black; font-size: 24px; }
      text::first-letter { fill: red; }
    </style>
    <text x="10" y="50">Abc</text>
  )svg",
                                      Vector2i(200, 100));

  css::RGBA observedFirstFill(0, 0, 0, 0);
  auto captureFirstFill = [&](Registry&, const components::ComputedTextComponent& text,
                              const TextParams&) {
    const auto firstIt = std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
      return std::string_view(span.text).substr(span.start, span.end - span.start) == "A";
    });
    ASSERT_NE(firstIt, text.spans.end());
    const auto* solid = std::get_if<PaintServer::Solid>(&firstIt->resolvedFill);
    ASSERT_THAT(solid, testing::NotNull());
    observedFirstFill = solid->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f);
  };
  EXPECT_CALL(renderer, beginFrame(_)).Times(2);
  EXPECT_CALL(renderer, endFrame()).Times(2);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(2));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(2));
  EXPECT_CALL(renderer, drawText(_, _, _)).Times(2).WillRepeatedly(captureFirstFill);

  driver.draw(document);
  EXPECT_THAT(observedFirstFill, Eq(css::RGBA(255, 0, 0, 255)));

  const auto styleEl = document.querySelector("#s");
  ASSERT_THAT(styleEl, testing::Optional(testing::_));
  styleEl->cast<SVGStyleElement>().setContents(
      "text { fill: black; font-size: 24px; }\n"
      "text::first-letter { fill: blue; }\n");

  driver.draw(document);
  EXPECT_THAT(observedFirstFill, Eq(css::RGBA(0, 0, 255, 255)));
}

TEST_F(RendererDriverTest, FirstLetterPseudoPatternStagesPatternSlot) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="red"/>
      </pattern>
    </defs>
    <style>
      text { fill: black; font-size: 24px; }
      text::first-letter { fill: url(#p); }
    </style>
    <text x="10" y="50">Abc</text>
  )svg",
                                      Vector2i(200, 100));

  int beginPatternCount = 0;
  std::vector<std::uint64_t> spanSlots;
  int drawPathInPattern = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _))
      .WillRepeatedly([&](const Box2d&, const Transform2d&) {
        ++beginPatternCount;
        return true;
      });
  EXPECT_CALL(renderer, endPatternTile(_, _))
      .WillRepeatedly([&](bool, std::optional<std::uint64_t> spanSlot) {
        if (spanSlot.has_value()) {
          spanSlots.push_back(*spanSlot);
        }
      });
  EXPECT_CALL(renderer, drawPath(_, _))
      .Times(AtLeast(1))
      .WillRepeatedly([&](const PathShape&, const StrokeParams&) {
        if (beginPatternCount > 0 && spanSlots.empty()) {
          ++drawPathInPattern;
        }
      });
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        const auto firstIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "A";
            });
        const auto restIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) == "bc";
            });
        ASSERT_NE(firstIt, text.spans.end());
        ASSERT_NE(restIt, text.spans.end());
        ASSERT_THAT(spanSlots, SizeIs(1));
        EXPECT_THAT(firstIt->fillPatternSlot, testing::Optional(spanSlots[0]));
        EXPECT_THAT(restIt->fillPatternSlot, Eq(std::nullopt));
      });

  driver.draw(document);
  EXPECT_EQ(beginPatternCount, 1);
  EXPECT_GE(drawPathInPattern, 1);
}

TEST_F(RendererDriverTest, EmitsImageDrawCallsWithClipAndTransform) {
  SVGDocument document = makeDocument(R"svg(
    <image x="1" y="1" width="4" height="2" href="dummy.png"
           image-rendering="high-quality" />
  )svg",
                                      Vector2i(10, 8));

  auto images = document.registry().view<components::ImageComponent>();
  ASSERT_FALSE(images.empty());

  for (const Entity entity : images) {
    auto& loaded = document.registry().emplace<components::LoadedImageComponent>(entity);
    loaded.image = ImageResource{};
    loaded.image->width = 2;
    loaded.image->height = 3;
    loaded.image->data = std::vector<uint8_t>(
        static_cast<size_t>(loaded.image->width * loaded.image->height * 4), 255);
  }

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, popTransform()).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushClip(HasClipRect())).Times(AtLeast(1));

  EXPECT_CALL(renderer,
              drawImage(_, AllOf(Field(&ImageParams::targetRect, BoxSizeEq(Vector2d(2, 3))),
                                 Field(&ImageParams::imageRendering, ImageRendering::HighQuality))))
      .Times(AtLeast(1));

  driver.draw(document);
}

TEST_F(RendererDriverTest, ProjectsInlineUseViewportClipThroughInstanceTransform) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <svg id="inner" x="40" y="40" width="80" height="80">
        <circle cx="100" cy="100" r="120" fill="green"/>
      </svg>
    </defs>
    <use href="#inner" width="100" height="150"/>
  )svg",
                                      Vector2i(200, 200));
  Transform2d currentTransform;
  std::vector<Box2d> projectedClipRects;
  ON_CALL(renderer, setTransform(_)).WillByDefault([&](const Transform2d& transform) {
    currentTransform = transform;
  });
  ON_CALL(renderer, pushClip(_)).WillByDefault([&](const ResolvedClip& clip) {
    if (clip.clipRect) {
      projectedClipRects.push_back(currentTransform.transformBox(*clip.clipRect));
    }
  });

  driver.draw(document);

  EXPECT_THAT(projectedClipRects,
              testing::Contains(Box2d(Vector2d(40.0, 40.0), Vector2d(140.0, 190.0))));
}

TEST_F(RendererDriverTest, AppliesDefaultPreserveAspectRatioWhenComponentMissing) {
  SVGDocument document = makeDocument(R"svg(
    <image x="2" y="0" width="6" height="4" href="dummy.png" />
  )svg",
                                      Vector2i(12, 6));

  auto images = document.registry().view<components::ImageComponent>();
  ASSERT_FALSE(images.empty());

  std::vector<Transform2d> transforms;
  EXPECT_CALL(renderer, pushTransform(_))
      .Times(testing::AtLeast(1))
      .WillRepeatedly([&](const Transform2d& transform) { transforms.push_back(transform); });

  const Box2d bounds = Box2d::FromXYWH(2, 0, 6, 4);

  for (const Entity entity : images) {
    document.registry().remove<components::PreserveAspectRatioComponent>(entity);

    auto& loaded = document.registry().emplace<components::LoadedImageComponent>(entity);
    loaded.image = ImageResource{};
    loaded.image->width = 3;
    loaded.image->height = 2;
    loaded.image->data = std::vector<uint8_t>(
        static_cast<size_t>(loaded.image->width * loaded.image->height * 4), 255);

    const Box2d intrinsicSize =
        Box2d::WithSize(Vector2d(loaded.image->width, loaded.image->height));
    const Transform2d expectedTransform =
        PreserveAspectRatio::Default().elementContentFromViewBoxTransform(bounds, intrinsicSize);
    EXPECT_THAT(transforms,
                testing::Not(testing::Contains(TransformNear(expectedTransform, 1e-6))));
  }

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushClip(HasClipRect())).Times(AtLeast(1));
  EXPECT_CALL(renderer, popClip()).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawImage(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, popTransform()).Times(AtLeast(1));

  driver.draw(document);

  const Box2d intrinsicSize = Box2d::WithSize(Vector2d(3, 2));
  const Transform2d expectedTransform =
      PreserveAspectRatio::Default().elementContentFromViewBoxTransform(bounds, intrinsicSize);
  EXPECT_THAT(transforms, testing::Contains(TransformNear(expectedTransform, 1e-6)));
}

TEST_F(RendererDriverTest, EmitsMaskSequenceForMaskedElement) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <mask id="m">
        <rect x="0" y="0" width="8" height="8" fill="white" />
      </mask>
    </defs>
    <rect x="0" y="0" width="8" height="8" fill="blue" mask="url(#m)" />
  )svg",
                                      Vector2i(8, 8));

  // Track the call sequence for mask operations.
  int pushMaskCount = 0;
  int transitionCount = 0;
  int popMaskCount = 0;
  int drawPathAfterTransition = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));

  EXPECT_CALL(renderer, pushMask(_, MaskType::Luminance))
      .WillRepeatedly([&](const std::optional<Box2d>&, MaskType) { ++pushMaskCount; });
  EXPECT_CALL(renderer, transitionMaskToContent()).WillRepeatedly([&]() {
    EXPECT_GE(pushMaskCount, 1) << "transitionMaskToContent called before pushMask";
    ++transitionCount;
  });
  EXPECT_CALL(renderer, popMask()).WillRepeatedly([&]() {
    EXPECT_GE(transitionCount, 1) << "popMask called before transitionMaskToContent";
    ++popMaskCount;
  });

  // The mask content and the masked element both emit drawPath calls.
  EXPECT_CALL(renderer, drawPath(_, _))
      .Times(AtLeast(1))
      .WillRepeatedly([&](const PathShape&, const StrokeParams&) {
        if (transitionCount > 0) {
          ++drawPathAfterTransition;
        }
      });

  driver.draw(document);

  EXPECT_GE(pushMaskCount, 1) << "pushMask should be called at least once";
  EXPECT_GE(transitionCount, 1) << "transitionMaskToContent should be called at least once";
  EXPECT_GE(popMaskCount, 1) << "popMask should be called at least once";
  EXPECT_EQ(pushMaskCount, popMaskCount) << "pushMask and popMask should be paired";
  EXPECT_GE(drawPathAfterTransition, 1)
      << "The masked element should be drawn after transitionMaskToContent";
}

class RendererGroupMaskTest : public RendererDriverTest,
                              public testing::WithParamInterface<bool> {};

TEST_P(RendererGroupMaskTest, KeepsMaskActiveThroughChildrenAndRestoresForSibling) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="16" height="16">
        <rect width="4" height="8" fill="white" />
      </mask>
    </defs>
    <g mask="url(#m)">
      <rect width="8" height="4" fill="red" />
      <g><rect y="4" width="8" height="4" fill="blue" /></g>
    </g>
    <rect x="12" width="4" height="8" fill="green" />
  )svg");

  std::vector<std::string_view> events;
  EXPECT_CALL(renderer, pushMask(_, MaskType::Luminance))
      .WillOnce([&](const std::optional<Box2d>&, MaskType) { events.push_back("push"); });
  EXPECT_CALL(renderer, transitionMaskToContent()).WillOnce([&]() { events.push_back("content"); });
  EXPECT_CALL(renderer, popMask()).WillOnce([&]() { events.push_back("pop"); });
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    events.push_back("draw");
  });

  if (GetParam()) {
    EXPECT_THAT(driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(16, 16)},
                                         Transform2d(), []() { return false; }),
                Eq(true));
  } else {
    driver.draw(document);
  }

  EXPECT_THAT(events,
              testing::ElementsAre("push", "draw", "content", "draw", "draw", "pop", "draw"));
}

INSTANTIATE_TEST_SUITE_P(Traversal, RendererGroupMaskTest, testing::Bool());

TEST_F(RendererDriverTest, EmitsMaskTypeFromReferencedMaskStyle) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <mask id="m" style="mask-type: alpha">
        <rect x="0" y="0" width="8" height="8" fill="black" />
      </mask>
    </defs>
    <rect x="0" y="0" width="8" height="8" fill="blue" mask="url(#m)" />
  )svg",
                                      Vector2i(8, 8));

  EXPECT_CALL(renderer, pushMask(_, MaskType::Alpha)).Times(1);

  driver.draw(document);
}

TEST_F(RendererDriverTest, EmitsIsolatedLayerForOpacity) {
  SVGDocument document = makeDocument(R"svg(
    <g opacity="0.5">
      <rect x="0" y="0" width="6" height="6" fill="red" />
    </g>
  )svg",
                                      Vector2i(8, 8));

  int pushLayerCount = 0;
  int popLayerCount = 0;
  double capturedOpacity = -1.0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  EXPECT_CALL(renderer, pushIsolatedLayer(_, _))
      .WillRepeatedly([&](double opacity, MixBlendMode blendMode) {
        ++pushLayerCount;
        capturedOpacity = opacity;
        EXPECT_EQ(blendMode, MixBlendMode::Normal) << "Default blend mode should be Normal";
      });
  EXPECT_CALL(renderer, popIsolatedLayer()).WillRepeatedly([&]() { ++popLayerCount; });

  driver.draw(document);

  EXPECT_GE(pushLayerCount, 1) << "pushIsolatedLayer should be called for opacity < 1.0";
  EXPECT_EQ(pushLayerCount, popLayerCount) << "push/pop should be paired";
  EXPECT_NEAR(capturedOpacity, 0.5, 1e-9) << "Opacity should be 0.5";
}

TEST_F(RendererDriverTest, EmitsIsolatedLayerForMixBlendMode) {
  SVGDocument document = makeDocument(R"svg(
    <g style="mix-blend-mode: multiply">
      <rect x="0" y="0" width="4" height="4" fill="green" />
    </g>
  )svg",
                                      Vector2i(8, 8));

  bool foundMultiplyBlend = false;
  int pushLayerCount = 0;
  int popLayerCount = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  EXPECT_CALL(renderer, pushIsolatedLayer(_, _))
      .WillRepeatedly([&](double opacity, MixBlendMode blendMode) {
        ++pushLayerCount;
        if (blendMode == MixBlendMode::Multiply) {
          foundMultiplyBlend = true;
          EXPECT_NEAR(opacity, 1.0, 1e-9) << "Opacity should be 1.0 when only blend mode is set";
        }
      });
  EXPECT_CALL(renderer, popIsolatedLayer()).WillRepeatedly([&]() { ++popLayerCount; });

  driver.draw(document);

  EXPECT_TRUE(foundMultiplyBlend)
      << "A pushIsolatedLayer call with Multiply blend mode is expected";
  EXPECT_EQ(pushLayerCount, popLayerCount) << "push/pop should be paired";
}

// The content of a pattern comes after the shape that it paints. If that shape is left out, its
// content must be left out too, and must not be drawn as a part of the document. Each pattern has
// content of another size. The fill of the 6x6 content is a pattern itself, and its 3x3 content
// comes after the last element of the outer pattern, so the skip must not end there.
TEST_F(RendererDriverTest, DamageCullingSkipsThePatternContentOfAShapeOutside) {
  SVGDocument document = makeDocument(R"svg(
    <pattern id="nested" width="8" height="8" patternUnits="userSpaceOnUse">
      <rect width="3" height="3" fill="blue"/>
    </pattern>
    <pattern id="in_fill" width="8" height="8" patternUnits="userSpaceOnUse">
      <rect width="6" height="6" fill="url(#nested)"/>
    </pattern>
    <pattern id="in_stroke" width="8" height="8" patternUnits="userSpaceOnUse">
      <rect width="5" height="5" fill="blue"/>
    </pattern>
    <pattern id="in_mask" width="8" height="8" patternUnits="userSpaceOnUse">
      <rect width="4" height="4" fill="blue"/>
    </pattern>
    <mask id="mask">
      <rect x="40" y="40" width="9" height="9" fill="url(#in_mask)"/>
      <rect width="30" height="30" fill="white"/>
    </mask>
    <rect id="first" x="40" y="40" width="9" height="9" fill="url(#in_fill)"/>
    <rect x="40" y="50" width="9" height="9" fill="red" stroke="url(#in_stroke)"/>
    <rect id="last" x="2" y="2" width="10" height="10" fill="red" mask="url(#mask)"/>
  )svg",
                                      Vector2i(64, 64));
  ParseWarningSink warningSink;
  RendererUtils::prepareDocumentForRendering(document, /*verbose=*/false, warningSink);
  RenderViewport viewport;
  viewport.size = Vector2d(64, 64);

  std::vector<Vector2d> drawnSizes;
  ON_CALL(renderer, drawPath(_, _)).WillByDefault([&](const PathShape& path, const StrokeParams&) {
    drawnSizes.push_back(path.pathOrEmpty().bounds().size());
  });

  driver.setConservativeEarlyLeafCulling(true);
  EXPECT_THAT(
      driver.drawEntityRangeIntoCurrentFrameInterruptibly(
          document.registry(), document.querySelector("#first")->unsafeEntityHandle().entity(),
          document.querySelector("#last")->unsafeEntityHandle().entity(), viewport, Transform2d(),
          Box2d(Vector2d(0, 0), Vector2d(20, 20)), {}),
      testing::IsTrue());
  EXPECT_THAT(drawnSizes, ElementsAre(Vector2dEq(Vector2d(30, 30)), Vector2dEq(Vector2d(10, 10))));
}

TEST_F(RendererDriverTest, EmitsPatternTileForPatternFill) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <pattern id="pat" x="0" y="0" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect x="0" y="0" width="2" height="2" fill="red" />
      </pattern>
    </defs>
    <rect x="0" y="0" width="8" height="8" fill="url(#pat)" />
  )svg",
                                      Vector2i(8, 8));

  int beginPatternCount = 0;
  int endPatternCount = 0;
  int drawPathInPattern = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));

  EXPECT_CALL(renderer, beginPatternTile(_, _))
      .WillRepeatedly([&](const Box2d& tileRect, const Transform2d&) {
        ++beginPatternCount;
        // Pattern tile should have the specified 4x4 size.
        EXPECT_NEAR(tileRect.width(), 4.0, 1e-6);
        EXPECT_NEAR(tileRect.height(), 4.0, 1e-6);
        return true;
      });
  EXPECT_CALL(renderer, endPatternTile(_, _))
      .WillRepeatedly([&](bool, std::optional<std::uint64_t>) { ++endPatternCount; });

  EXPECT_CALL(renderer, drawPath(_, _))
      .Times(AtLeast(1))
      .WillRepeatedly([&](const PathShape&, const StrokeParams&) {
        if (beginPatternCount > 0 && endPatternCount == 0) {
          ++drawPathInPattern;
        }
      });

  driver.draw(document);

  EXPECT_GE(beginPatternCount, 1) << "beginPatternTile should be called for pattern fill";
  EXPECT_EQ(beginPatternCount, endPatternCount) << "begin/end pattern tile should be paired";
  EXPECT_GE(drawPathInPattern, 1) << "Pattern content should be drawn between begin and end";
}

TEST_F(RendererDriverTest, TextStagesATileOnlyForASpansOwnPattern) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Text whose spans paint only the text's own paint stages no span tile and records no span
  // pattern; a span pattern is staged once for every span that references it, as the instance's
  // entry 0. A span that the text system hides, by its own state or an ancestor's, paints no
  // glyphs, so its pattern is staged only when a shown span also references it.
  struct Case {
    std::string_view label;
    std::string_view content;
    int elementTiles;
    int spanTiles;
  };
  const std::array<Case, 7> cases = {{
      {"solid", R"svg(fill="red">Te<tspan fill="blue">xt</tspan>)svg", 0, 0},
      {"text_pattern",
       R"svg(fill="url(#a)">T<tspan fill="url(#a)">e</tspan><tspan fill="red">x</tspan>t)svg", 1,
       0},
      {"span_pattern",
       R"svg(fill="url(#a)">T<tspan fill="url(#b)">e</tspan><tspan fill="url(#b)">x</tspan>t)svg",
       1, 1},
      {"span_pattern_in_solid_text", R"svg(fill="red">Te<tspan stroke="url(#b)">xt</tspan>)svg", 0,
       1},
      {"span_pattern_under_hidden_span",
       R"svg(fill="red">Te<tspan display="none"><tspan fill="url(#b)">xt</tspan></tspan>)svg", 0,
       0},
      {"span_pattern_under_unmatched_language",
       R"svg(fill="red">Te<tspan systemLanguage="zz"><tspan fill="url(#b)">xt</tspan></tspan>)svg",
       0, 0},
      {"span_pattern_also_shown",
       R"svg(fill="red">T<tspan display="none"><tspan fill="url(#b)">e</tspan></tspan><tspan
           fill="url(#b)">xt</tspan>)svg",
       0, 1},
  }};
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testCase.label);
    SVGDocument document = makeDocument(std::string(R"svg(<defs>
          <pattern id="a" width="4" height="4" patternUnits="userSpaceOnUse">
            <rect width="2" height="2" fill="red"/></pattern>
          <pattern id="b" width="4" height="4" patternUnits="userSpaceOnUse">
            <rect width="2" height="2" fill="blue"/></pattern>
        </defs><text id="text" x="2" y="20" font-size="16" )svg") +
                                            std::string(testCase.content) + "</text>",
                                        Vector2i(64, 32));
    int elementTiles = 0;
    std::vector<std::uint64_t> spanSlots;
    std::size_t spansWithSlots = 0;
    EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(::testing::Return(true));
    EXPECT_CALL(renderer, endPatternTile(_, _))
        .WillRepeatedly([&](bool, std::optional<std::uint64_t> spanSlot) {
          if (spanSlot.has_value()) {
            spanSlots.push_back(*spanSlot);
          } else {
            ++elementTiles;
          }
        });
    EXPECT_CALL(renderer, drawText(_, _, _))
        .WillRepeatedly(
            [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
              spansWithSlots += static_cast<std::size_t>(
                  std::count_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
                    return span.fillPatternSlot.has_value() || span.strokePatternSlot.has_value();
                  }));
            });

    driver.draw(document);

    EXPECT_EQ(elementTiles, testCase.elementTiles);
    EXPECT_THAT(spanSlots, testing::SizeIs(testCase.spanTiles));
    const auto text = document.querySelector("#text");
    ASSERT_THAT(text, testing::Optional(testing::_));
    const int textDrawOrder =
        document.registry()
            .get<components::RenderingInstanceComponent>(text->unsafeEntityHandle().entity())
            .drawOrder;
    for (const std::uint64_t slot : spanSlots) {
      // Entry 0 of the span patterns of the text instance, in the first document drawn.
      EXPECT_EQ(slot & 0xFFFFu, 0u);
      EXPECT_EQ((slot >> 16) & 0xFFFFFFFFu, static_cast<std::uint32_t>(textDrawOrder));
      EXPECT_EQ(slot >> 48, 0u);
    }
    std::size_t recordedSpanPatterns = 0;
    for (auto&& [entity, instance] :
         document.registry().view<components::RenderingInstanceComponent>().each()) {
      recordedSpanPatterns += instance.spanPatternPaints.size();
    }
    EXPECT_EQ(recordedSpanPatterns, static_cast<std::size_t>(testCase.spanTiles));
    if (testCase.spanTiles == 0) {
      EXPECT_EQ(spansWithSlots, 0u);
    } else {
      EXPECT_GE(spansWithSlots, 1u);
    }
    ::testing::Mock::VerifyAndClearExpectations(&renderer);
  }
}

/// A mock renderer that reports each call of \ref RendererInterface::recordLostContent.
class LostContentRenderer : public MockRendererInterface {
public:
  MOCK_METHOD(void, recordLostContent, (), (override));
};

TEST_F(RendererDriverTest, PatternLineWithoutASlotCountsAsLostContent) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // A line over the limit of the recorded patterns has no slot. The second case removes the entry
  // of the line, which gives the same instance.
  for (const bool hasSlot : {true, false}) {
    SCOPED_TRACE(testing::Message() << "hasSlot=" << hasSlot);
    SVGDocument document = makeDocument(R"svg(
        <clipPath id="all"><rect width="64" height="32"/></clipPath>
        <pattern id="pat" width="4" height="4" patternUnits="userSpaceOnUse">
          <rect width="2" height="2" fill="red"/></pattern>
        <text x="2" y="20" font-size="16" fill="url(#pat)" text-decoration="underline"><tspan
          id="span" clip-path="url(#all)" fill="green">Text</tspan></text>)svg",
                                        Vector2i(64, 32));
    ParseWarningSink warnings;
    RendererUtils::prepareDocumentForRendering(document, /*verbose=*/false, warnings);
    const Entity span = document.querySelector("#span")->unsafeEntityHandle().entity();
    auto& instance = document.registry().get<components::RenderingInstanceComponent>(span);
    EXPECT_THAT(instance.spanPatternPaints, SizeIs(1));
    if (!hasSlot) {
      instance.spanPatternPaints.clear();
    }

    ::testing::NiceMock<LostContentRenderer> lostContentRenderer;
    ON_CALL(lostContentRenderer, beginPatternTile(_, _)).WillByDefault(::testing::Return(true));
    EXPECT_CALL(lostContentRenderer, drawText(_, _, _)).Times(1);
    EXPECT_CALL(lostContentRenderer, recordLostContent())
        .Times(hasSlot ? ::testing::Exactly(0) : AtLeast(1));
    RenderViewport viewport;
    viewport.size = Vector2d(64, 32);
    RendererDriver(lostContentRenderer)
        .drawEntityRange(document.registry(), span, span, viewport, Transform2d());
  }
}

TEST_F(RendererDriverTest, UseContentStagesOneTileForEachShape) {
  // A `<use>` paints nothing itself, so each shape in it stages the inherited pattern once. Only a
  // filter on the `<use>` can read its paint.
  struct Case {
    std::string_view label;
    std::string_view content;
    int tiles;
  };
  const std::array<Case, 9> cases = {{
      {"no_use", R"svg(<rect width="8" height="8" fill="url(#pat)"/>)svg", 1},
      {"shape", R"svg(<use href="#shape" fill="url(#pat)"/>)svg", 1},
      {"group", R"svg(<use href="#group" fill="url(#pat)"/>)svg", 2},
      {"nested", R"svg(<use href="#nested" fill="url(#pat)"/>)svg", 1},
      {"fill_and_stroke", R"svg(<use href="#shape" fill="url(#pat)" stroke="url(#pat)"/>)svg", 2},
      {"filter", R"svg(<use href="#shape" fill="url(#pat)" filter="url(#f)"/>)svg", 2},
      {"group_in_mask",
       R"svg(<mask id="m"><use href="#group" fill="url(#pat)"/></mask>
             <rect width="8" height="8" mask="url(#m)"/>)svg",
       2},
      {"group_in_marker",
       R"svg(<marker id="k" markerUnits="userSpaceOnUse" markerWidth="8" markerHeight="8">
               <use href="#group" fill="url(#pat)"/></marker>
             <path d="M0 0H8" fill="none" marker-start="url(#k)"/>)svg",
       2},
      // One of the three tiles is the outer pattern.
      {"group_in_pattern",
       R"svg(<pattern id="outer" width="8" height="8" patternUnits="userSpaceOnUse">
               <use href="#group" fill="url(#pat)"/></pattern>
             <rect width="8" height="8" fill="url(#outer)"/>)svg",
       3},
  }};
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testCase.label);
    SVGDocument document = makeDocument(std::string(R"svg(<defs>
          <pattern id="pat" width="4" height="4" patternUnits="userSpaceOnUse">
            <rect width="2" height="2" fill="red"/></pattern>
          <filter id="f"><feOffset in="FillPaint"/></filter>
          <rect id="shape" width="8" height="8"/>
          <g id="group"><rect width="4" height="8"/><rect x="4" width="4" height="8"/></g>
          <g id="nested"><use href="#shape"/></g>
        </defs>)svg") + std::string(testCase.content),
                                        Vector2i(8, 8));
    int begun = 0;
    int ended = 0;
    EXPECT_CALL(renderer, beginPatternTile(_, _))
        .WillRepeatedly([&](const Box2d&, const Transform2d&) {
          ++begun;
          return true;
        });
    EXPECT_CALL(renderer, endPatternTile(_, _))
        .WillRepeatedly([&](bool, std::optional<std::uint64_t>) { ++ended; });

    driver.draw(document);

    EXPECT_EQ(begun, testCase.tiles);
    EXPECT_EQ(ended, testCase.tiles);
    ::testing::Mock::VerifyAndClearExpectations(&renderer);
  }
}

TEST_F(RendererDriverTest, UseContentCountsALostPatternOnceForEachShapeThatShowsIt) {
  // The tile is too small to draw. A `<use>` loses nothing itself, unless a filter reads its paint.
  struct Case {
    std::string_view label;
    std::string_view content;
    std::uint64_t losses;
  };
  constexpr Case kCases[] = {
      {"no_use", R"svg(<rect width="8" height="8" fill="url(#lost)"/>)svg", 1},
      {"shape", R"svg(<use href="#shape" fill="url(#lost)"/>)svg", 1},
      {"group", R"svg(<use href="#group" fill="url(#lost)"/>)svg", 2},
      {"nested", R"svg(<use href="#nested" fill="url(#lost)"/>)svg", 1},
      {"fill_and_stroke", R"svg(<use href="#shape" fill="url(#lost)" stroke="url(#lost)"/>)svg", 2},
      {"opaque_shape_in_a_transparent_use",
       R"svg(<use href="#opaque" fill="url(#lost)" fill-opacity="0"/>)svg", 1},
      {"filter", R"svg(<use href="#shape" fill="url(#lost)" filter="url(#f)"/>)svg", 2},
      {"shape_with_its_own_paint", R"svg(<use href="#white" fill="url(#lost)"/>)svg", 0},
      {"transparent_shape", R"svg(<use href="#transparent" fill="url(#lost)"/>)svg", 0},
      {"hidden_shape", R"svg(<use href="#hidden" fill="url(#lost)"/>)svg", 0},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    SVGDocument document = makeDocument(std::string(R"svg(<defs>
          <pattern id="lost" width="1e-17" height="1e-17" patternUnits="userSpaceOnUse">
            <rect width="8" height="8"/></pattern>
          <filter id="f"><feOffset in="FillPaint"/></filter>
          <rect id="shape" width="8" height="8"/>
          <g id="group"><rect width="4" height="8"/><rect x="4" width="4" height="8"/></g>
          <g id="nested"><use href="#shape"/></g>
          <rect id="opaque" width="8" height="8" fill-opacity="1"/>
          <rect id="white" width="8" height="8" fill="white"/>
          <rect id="transparent" width="8" height="8" fill-opacity="0"/>
          <rect id="hidden" width="8" height="8" visibility="hidden"/>
        </defs>)svg") + std::string(testCase.content),
                                        Vector2i(8, 8));
    RendererCssMaskWorkBudget budget;
    EXPECT_CALL(renderer, cssMaskWorkBudget()).WillRepeatedly(::testing::Return(&budget));

    driver.draw(document);

    EXPECT_THAT(budget.refusals, testing::Eq(testCase.losses));
    ::testing::Mock::VerifyAndClearExpectations(&renderer);
  }
}

TEST_F(RendererDriverTest, RejectedPatternTileSkipsContentAndEndCommand) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <pattern id="pat" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="2" height="2" fill="red" />
      </pattern>
    </defs>
    <rect width="8" height="8" fill="url(#pat)" />
  )svg",
                                      Vector2i(8, 8));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillOnce(::testing::Return(false));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(0);
  EXPECT_CALL(renderer, drawPath(_, _)).Times(1);

  driver.draw(document);
}

TEST_F(RendererDriverTest, DrawsEllipseAndRectAsPath) {
  SVGDocument document = makeDocument(R"svg(
    <ellipse cx="6" cy="6" rx="4" ry="3" fill="blue" />
    <rect x="0" y="0" width="5" height="3" fill="red" />
  )svg",
                                      Vector2i(12, 12));

  int drawPathCount = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));

  // The RendererDriver converts all shapes (ellipse, rect, etc.) to paths via
  // ComputedPathComponent, so drawPath should be called for each visible shape element.
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    ++drawPathCount;
  });

  // drawRect and drawEllipse are backend-level optimizations, not used by RendererDriver.
  EXPECT_CALL(renderer, drawRect(_, _)).Times(0);
  EXPECT_CALL(renderer, drawEllipse(_, _)).Times(0);

  driver.draw(document);

  EXPECT_GE(drawPathCount, 2) << "Both the ellipse and the rect should be drawn via drawPath";
}

TEST_F(RendererDriverTest, AccumulatesTransformsForNestedGroups) {
  SVGDocument document = makeDocument(R"svg(
    <g transform="translate(10, 0)">
      <g transform="translate(0, 20)">
        <rect x="0" y="0" width="2" height="2" fill="red" />
      </g>
    </g>
  )svg",
                                      Vector2i(40, 40));

  std::vector<Transform2d> setTransformCalls;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  EXPECT_CALL(renderer, setTransform(_))
      .Times(AtLeast(1))
      .WillRepeatedly(
          [&](const Transform2d& transform) { setTransformCalls.push_back(transform); });

  driver.draw(document);

  // The inner rect should receive a combined translate(10, 20) transform.
  // The driver computes absolute transforms during preparation and sets them via setTransform.
  const Transform2d expectedCombined = Transform2d::Translate(Vector2d(10, 20));
  EXPECT_THAT(setTransformCalls, testing::Contains(TransformNear(expectedCombined, 1e-6)))
      << "setTransform should be called with the combined translate(10, 20) transform";

  // Also verify that the outer group's translate(10, 0) transform appears separately.
  const Transform2d outerTransform = Transform2d::Translate(Vector2d(10, 0));
  EXPECT_THAT(setTransformCalls, testing::Contains(TransformNear(outerTransform, 1e-6)))
      << "setTransform should be called with translate(10, 0) for the outer group";
}

TEST_F(RendererDriverTest, AppliesSurfaceTransformAfterEntityTransform) {
  SVGDocument document = makeDocument(R"svg(
    <rect width="4" height="4" fill="red" transform="translate(10, 0)" />
  )svg",
                                      Vector2i(40, 40));

  std::vector<Transform2d> setTransformCalls;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_))
      .Times(AtLeast(1))
      .WillRepeatedly(
          [&](const Transform2d& transform) { setTransformCalls.push_back(transform); });

  RenderViewport viewport;
  viewport.size = Vector2d(40, 40);
  viewport.devicePixelRatio = 1.0;
  driver.draw(document, viewport, Transform2d::Scale(2.0));

  const Transform2d expectedTransform =
      Transform2d::Translate(Vector2d(10.0, 0.0)) * Transform2d::Scale(2.0);
  EXPECT_THAT(setTransformCalls, testing::Contains(TransformNear(expectedTransform, 1e-6)))
      << "The editor output surface transform must be applied after entity-to-canvas transforms.";
}

// Every pass of a shape draw is placed with the shape's own CTM, `worldFromEntity *
// surfaceFromCanvas`. The `non-scaling-stroke` host-space stroke pass is the one pass that leaves
// that CTM to draw the mapped centerline, so it has to put it back: under `paint-order: stroke
// fill` the fill that follows draws with whatever the stroke pass left behind, and any reversal of
// the composition is visible once `surfaceFromCanvas` is not identity. The default paint order
// draws the fill before the stroke pass and is the control.
TEST_F(RendererDriverTest, HostSpaceStrokeRestoresShapeTransformForFollowingFill) {
  const Transform2d surfaceFromCanvas = Transform2d::Translate(Vector2d(10, 20));
  const Transform2d entityFromLocal = Transform2d::Scale(Vector2d(2, 1));
  const Transform2d expectedFillTransform = entityFromLocal * surfaceFromCanvas;

  // Records the renderer transform in effect at the fill-only `drawPath` of a single-shape
  // document, which is the CTM the fill is actually placed with.
  const auto fillTransformFor = [&](std::string_view paintOrderStyle) {
    ::testing::NiceMock<MockRendererInterface> probeRenderer;
    RendererDriver probeDriver{probeRenderer};

    SVGDocument document = makeDocument(
        std::string(
            R"svg(<path d="M 4 4 L 20 4" fill="red" stroke="black" stroke-width="4")svg"
            R"svg( transform="scale(2, 1)" vector-effect="non-scaling-stroke" style=")svg") +
            std::string(paintOrderStyle) + R"svg(" />)svg",
        Vector2i(80, 40));

    Transform2d currentTransform;
    bool fillOnlyPaint = false;
    std::optional<Transform2d> fillTransform;

    EXPECT_CALL(probeRenderer, setTransform(_)).WillRepeatedly([&](const Transform2d& transform) {
      currentTransform = transform;
    });
    EXPECT_CALL(probeRenderer, setPaint(_)).WillRepeatedly([&](const PaintParams& paint) {
      fillOnlyPaint = paint.drawFillComponent && !paint.drawStrokeComponent;
    });
    EXPECT_CALL(probeRenderer, drawPath(_, _))
        .WillRepeatedly([&](const PathShape& shape, const StrokeParams&) {
          if (fillOnlyPaint) {
            fillTransform = currentTransform;
          } else if (shape.hostFromLocal.has_value()) {
            // The host-space centerline is already in canvas space, so it is drawn with the
            // canvas-to-surface transform alone, and it carries the CTM that produced it.
            EXPECT_THAT(currentTransform, TransformNear(surfaceFromCanvas, 1e-6))
                << "the host-space stroke must be drawn with surfaceFromCanvas alone";
            EXPECT_THAT(*shape.hostFromLocal, TransformNear(entityFromLocal, 1e-6))
                << "the host-space geometry must carry the CTM that produced it";
          }
        });

    RenderViewport viewport;
    viewport.size = Vector2d(80, 40);
    viewport.devicePixelRatio = 1.0;
    probeDriver.draw(document, viewport, surfaceFromCanvas);
    return fillTransform;
  };

  const std::optional<Transform2d> defaultOrderFill = fillTransformFor("");
  ASSERT_TRUE(defaultOrderFill.has_value())
      << "the default paint order must emit a fill-only drawPath for this shape";
  EXPECT_THAT(*defaultOrderFill, TransformNear(expectedFillTransform, 1e-6))
      << "the control fill must use worldFromEntity * surfaceFromCanvas";

  const std::optional<Transform2d> strokeFirstFill = fillTransformFor("paint-order: stroke fill;");
  ASSERT_TRUE(strokeFirstFill.has_value())
      << "paint-order: stroke fill must emit a fill-only drawPath for this shape";
  EXPECT_THAT(*strokeFirstFill, TransformNear(expectedFillTransform, 1e-6))
      << "a fill drawn after the host-space stroke pass must keep the shape's own CTM";
}

TEST_F(RendererDriverTest, SurfaceTransformCullUsesEntityThenSurfaceOrder) {
  SVGDocument document = makeDocument(R"svg(
    <rect width="4" height="4" fill="red" transform="translate(100, 0)" />
  )svg",
                                      Vector2i(200, 40));

  int drawPathCount = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    ++drawPathCount;
  });

  RenderViewport viewport;
  viewport.size = Vector2d(20, 20);
  viewport.devicePixelRatio = 1.0;
  driver.draw(document, viewport,
              Transform2d::Translate(Vector2d(-100.0, 0.0)) * Transform2d::Scale(2.0));

  EXPECT_EQ(drawPathCount, 1)
      << "The translated rect lands inside the bounded output only if culling applies the entity "
         "transform before the canvas-to-surface transform.";
}

/// Culling skips a shape outside the picture, but not one whose corners are not finite, because its
/// box does not tell where it is.
TEST_F(RendererDriverTest, CullsAShapeOnlyIfItsPlaceIsKnown) {
  struct Case {
    std::string_view label;
    std::string_view shape;
    int draws;
  };
  constexpr Case kCases[] = {
      {"inside", R"svg(<rect width="4" height="4"/>)svg", 1},
      {"outside", R"svg(<rect x="100" width="4" height="4"/>)svg", 0},
      {"huge and outside", R"svg(<rect x="100" width="1e300" height="1e300"/>)svg", 0},
      {"turned past double",
       R"svg(<rect width="1e300" height="1e300"
                   transform="translate(10 -30) rotate(45) scale(1e10)"/>)svg",
       1},
      {"turned the other way past double",
       R"svg(<rect width="1e300" height="1e300"
                   transform="translate(-30 10) rotate(315) scale(1e10)"/>)svg",
       1},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.label);
    SVGDocument document = makeDocument(c.shape, Vector2i(20, 20));
    int draws = 0;
    EXPECT_CALL(renderer, beginFrame(_)).Times(1);
    EXPECT_CALL(renderer, endFrame()).Times(1);
    EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
    EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
    EXPECT_CALL(renderer, drawPath(_, _))
        .WillRepeatedly([&](const PathShape&, const StrokeParams&) { ++draws; });

    driver.draw(document, RenderViewport{.size = Vector2d(20, 20), .devicePixelRatio = 1.0},
                Transform2d());

    EXPECT_THAT(draws, testing::Eq(c.draws));
    testing::Mock::VerifyAndClearExpectations(&renderer);
  }
}

/// Culling skips the content of a marker, mask or pattern outside the picture, unless a filter
/// around it is open. A filter cannot move the content of a pattern into its tile, and the mask of
/// an element applies after the filter of the same element.
TEST_F(RendererDriverTest, CullsMarkerMaskAndPatternContentOnlyOutsideFilters) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  struct Case {
    std::string_view label;
    std::string_view content;
    int draws;
  };
  constexpr Case kCases[] = {
      {"marker", R"svg(<path d="M5 5 H6" marker-start="url(#marker)"/>)svg", 0},
      {"marker of a filtered path",
       R"svg(<path d="M5 5 H6" marker-start="url(#marker)" filter="url(#f)"/>)svg", 1},
      {"marker in a filtered group",
       R"svg(<g filter="url(#f)"><path d="M5 5 H6" marker-start="url(#marker)"/></g>)svg", 1},
      {"marker after a filtered group",
       R"svg(<g filter="url(#f)"><rect width="8" height="8"/></g>
             <path d="M5 5 H6" marker-start="url(#marker)"/>)svg",
       0},
      {"mask", R"svg(<rect width="8" height="8" mask="url(#mask)"/>)svg", 0},
      {"mask of a filtered shape",
       R"svg(<rect width="8" height="8" mask="url(#mask)" filter="url(#f)"/>)svg", 0},
      {"mask in a filtered group",
       R"svg(<g filter="url(#f)"><rect width="8" height="8" mask="url(#mask)"/></g>)svg", 1},
      {"mask layers", R"svg(<rect width="8" height="8" style="mask-image: url(#mask), none"/>)svg",
       0},
      {"mask layers in a filtered group",
       R"svg(<g filter="url(#f)">
               <rect width="8" height="8" style="mask-image: url(#mask), none"/></g>)svg",
       1},
      {"pattern", R"svg(<rect width="8" height="8" fill="url(#outside)"/>)svg", 0},
      {"pattern in a filtered group",
       R"svg(<g filter="url(#f)"><rect width="8" height="8" fill="url(#outside)"/></g>)svg", 0},
      {"pattern with content in its tile, in a filtered group",
       R"svg(<g filter="url(#f)"><rect width="8" height="8" fill="url(#inside)"/></g>)svg", 1},
  };
  ON_CALL(renderer, beginPatternTile(_, _)).WillByDefault(::testing::Return(true));
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    SVGDocument document = makeDocument(std::string(R"svg(
        <filter id="f" filterUnits="userSpaceOnUse" x="-200" y="-200" width="600" height="600">
          <feOffset dx="-90"/></filter>
        <marker id="marker" markerUnits="userSpaceOnUse" markerWidth="8" markerHeight="8"
                overflow="visible"><rect x="100" width="3" height="5"/></marker>
        <mask id="mask" maskUnits="userSpaceOnUse" x="-200" y="-200" width="600" height="600">
          <rect x="100" width="3" height="5" fill="white"/></mask>
        <pattern id="outside" width="8" height="8" patternUnits="userSpaceOnUse">
          <rect x="100" width="3" height="5"/></pattern>
        <pattern id="inside" width="8" height="8" patternUnits="userSpaceOnUse">
          <rect width="3" height="5"/></pattern>)svg") +
                                            std::string(testCase.content),
                                        Vector2i(20, 20));
    int draws = 0;
    EXPECT_CALL(renderer, drawPath(_, _))
        .WillRepeatedly([&](const PathShape& shape, const StrokeParams&) {
          draws += shape.pathOrEmpty().bounds().size() == Vector2d(3, 5) ? 1 : 0;
        });

    driver.draw(document);

    EXPECT_THAT(draws, testing::Eq(testCase.draws));
    testing::Mock::VerifyAndClearExpectations(&renderer);
  }
}

TEST_F(RendererDriverTest, CullingUsesNonScalingStrokeAdjustedWidth) {
  // Under `vector-effect: non-scaling-stroke` with a downscaling CTM the
  // effective stroke width is larger than the authored value (the draw path
  // divides the local width by the CTM scale). The rect body lies entirely
  // left of the viewport: with scale(0.1), its device-space geometry spans
  // x in [-8, -2] and the authored 6px stroke only inflates that to
  // [-8.3, -1.7] - fully outside even with cull slack. The *effective* local
  // stroke is 6 / 0.1 = 60, whose right half reaches device x = 1, inside the
  // viewport. Culling must use the adjusted width, or this visible stroke
  // sliver is dropped.
  SVGDocument document = makeDocument(R"svg(
    <rect x="-80" y="0" width="60" height="1000" fill="none" stroke="red" stroke-width="6"
          vector-effect="non-scaling-stroke" transform="scale(0.1)" />
  )svg",
                                      Vector2i(100, 100));

  int drawPathCount = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    ++drawPathCount;
  });

  RenderViewport viewport;
  viewport.size = Vector2d(100, 100);
  viewport.devicePixelRatio = 1.0;
  driver.draw(document, viewport, Transform2d());

  EXPECT_GE(drawPathCount, 1)
      << "A non-scaling-stroke whose effective width reaches into the viewport must not be "
         "culled based on the narrower authored stroke width.";
}

/// A stroke width written in a unit, with the outline that puts its reach onto the canvas.
struct UnitStrokeWidthCase {
  const char* name;
  const char* path;
  /// Right edge of the stroke: the outline's right edge, x = -18, plus half the resolved width.
  double strokeRightEdge;
};

/// Names the case in test failure output.
void PrintTo(const UnitStrokeWidthCase& testCase, std::ostream* os) {
  *os << testCase.name;
}

class RendererDriverUnitStrokeWidthTest
    : public RendererDriverTest,
      public ::testing::WithParamInterface<UnitStrokeWidthCase> {};

// The viewport cull and the range bounds pad a shape by the width the draw resolves. A thin outline
// left of a 400x100 canvas whose stroke reaches onto it (80, 58.3 and 96 user units wide) must be
// drawn and bounded on the canvas; its bare number (5, 20 or 1) would keep it off, and the cull
// would drop it.
TEST_P(RendererDriverUnitStrokeWidthTest, StrokeWidthUnitsResolveBeforeBounding) {
  SVGDocument document = makeDocument(GetParam().path, Vector2i(400, 100));

  int drawPathCount = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(::testing::AnyNumber());
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    ++drawPathCount;
  });
  RenderViewport viewport;
  viewport.size = Vector2d(400, 100);
  viewport.devicePixelRatio = 1.0;
  driver.draw(document, viewport, Transform2d());
  EXPECT_THAT(drawPathCount, Eq(1)) << "The viewport cull dropped a visible stroke";

  const auto element = document.querySelector("#stroke");
  ASSERT_THAT(element, testing::Ne(std::nullopt));
  const Entity entity = element->entityHandle().entity();
  const auto bounds = driver.computeEntityRangeBounds(
      document.registry(), entity, entity, RenderViewport{.size = Vector2d(400, 100)},
      Transform2d(), RendererDriver::EntityRangeBoundsOptions{.clipToCanvas = false});
  ASSERT_THAT(bounds, testing::Ne(std::nullopt));
  EXPECT_THAT(bounds->bottomRight.x, ::testing::DoubleNear(GetParam().strokeRightEdge, 1e-3))
      << "The range bounds must reach exactly as far as the resolved stroke";
}

// The outline is 4 units wide, so its own bounds are not degenerate and the cull can bound it.
INSTANTIATE_TEST_SUITE_P(
    Units, RendererDriverUnitStrokeWidthTest,
    ::testing::Values(
        UnitStrokeWidthCase{"em", R"svg(<path id="stroke" d="M -22 0 H -18 V 100 H -22 Z"
          stroke="red" stroke-width="5em" font-size="16" stroke-linejoin="round" fill="none"/>)svg",
                            -18.0 + 40.0},
        UnitStrokeWidthCase{"percent", R"svg(<path id="stroke" d="M -22 0 H -18 V 100 H -22 Z"
          stroke="red" stroke-width="20%" stroke-linejoin="round" fill="none"/>)svg",
                            -18.0 + 0.1 * std::sqrt((400.0 * 400.0 + 100.0 * 100.0) / 2.0)},
        UnitStrokeWidthCase{"inch", R"svg(<path id="stroke" d="M -22 0 H -18 V 100 H -22 Z"
          stroke="red" stroke-width="1in" stroke-linejoin="round" fill="none"/>)svg",
                            -18.0 + 48.0}),
    [](const ::testing::TestParamInfo<UnitStrokeWidthCase>& info) { return info.param.name; });

TEST_F(RendererDriverTest, EmitsIsolatedLayerForOpacityWithBlendMode) {
  SVGDocument document = makeDocument(R"svg(
    <g opacity="0.7" style="mix-blend-mode: screen">
      <rect x="0" y="0" width="6" height="6" fill="blue" />
    </g>
  )svg",
                                      Vector2i(8, 8));

  bool foundScreenWithOpacity = false;
  int pushLayerCount = 0;
  int popLayerCount = 0;

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  EXPECT_CALL(renderer, pushIsolatedLayer(_, _))
      .WillRepeatedly([&](double opacity, MixBlendMode blendMode) {
        ++pushLayerCount;
        if (blendMode == MixBlendMode::Screen) {
          foundScreenWithOpacity = true;
          EXPECT_NEAR(opacity, 0.7, 1e-9);
        }
      });
  EXPECT_CALL(renderer, popIsolatedLayer()).WillRepeatedly([&]() { ++popLayerCount; });

  driver.draw(document);

  EXPECT_TRUE(foundScreenWithOpacity)
      << "pushIsolatedLayer should be called with Screen blend mode and opacity 0.7";
  EXPECT_EQ(pushLayerCount, popLayerCount) << "push/pop should be paired";
}

TEST_F(RendererDriverTest, DrawEntityRangeDefersSubtreeCleanupAndAppliesBaseTransform) {
  SVGDocument document = makeDocument(R"svg(
    <g opacity="0.5">
      <rect x="1" y="2" width="6" height="4" fill="red" />
    </g>
  )svg",
                                      Vector2i(20, 20));

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  ASSERT_FALSE(warnings.hasWarnings());

  Entity subtreeRoot = entt::null;
  Entity subtreeLast = entt::null;
  for (auto view = document.registry().view<components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (instance.subtreeInfo.has_value()) {
      subtreeRoot = entity;
      subtreeLast = instance.subtreeInfo->lastRenderedEntity;
      break;
    }
  }

  ASSERT_TRUE(subtreeRoot != entt::null);
  ASSERT_TRUE(subtreeLast != entt::null);

  std::vector<Transform2d> transforms;
  int pushLayerCount = 0;
  int popLayerCount = 0;
  const Transform2d baseTransform = Transform2d::Translate(Vector2d(5, 7));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_))
      .Times(AtLeast(1))
      .WillRepeatedly([&](const Transform2d& transform) { transforms.push_back(transform); });
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushIsolatedLayer(0.5, MixBlendMode::Normal))
      .WillOnce([&](double, MixBlendMode) { ++pushLayerCount; });
  EXPECT_CALL(renderer, popIsolatedLayer()).WillOnce([&]() { ++popLayerCount; });

  RenderViewport viewport;
  viewport.size = Vector2d(20, 20);
  viewport.devicePixelRatio = 1.0;

  driver.drawEntityRange(document.registry(), subtreeRoot, subtreeLast, viewport, baseTransform);

  EXPECT_EQ(pushLayerCount, 1);
  EXPECT_EQ(popLayerCount, 1);
  EXPECT_THAT(transforms, testing::Contains(TransformNear(baseTransform, 1e-6)));
}

TEST_F(RendererDriverTest, InterruptibleEntityRangeStopsBeforeSecondShape) {
  SVGDocument document = makeDocument(R"svg(
    <rect x="1" y="1" width="4" height="4" fill="red" />
    <rect x="7" y="1" width="4" height="4" fill="green" />
    <rect x="13" y="1" width="4" height="4" fill="blue" />
  )svg",
                                      Vector2i(20, 8));

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  ASSERT_FALSE(warnings.hasWarnings());

  std::vector<Entity> pathEntities;
  RenderingInstanceView view(document.registry());
  while (!view.done()) {
    const auto& instance = view.get();
    if (instance.dataHandle(document.registry()).all_of<components::ComputedPathComponent>()) {
      pathEntities.push_back(view.currentEntity());
    }
    view.advance();
  }
  ASSERT_EQ(pathEntities.size(), 3u);

  int drawPathCount = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    ++drawPathCount;
  });

  RenderViewport viewport;
  viewport.size = Vector2d(20, 8);
  viewport.devicePixelRatio = 1.0;

  const bool completed = driver.drawEntityRangeInterruptibly(
      document.registry(), pathEntities.front(), pathEntities.back(), viewport, Transform2d(),
      [&]() { return drawPathCount >= 1; });

  EXPECT_FALSE(completed);
  EXPECT_EQ(drawPathCount, 1)
      << "cancellation must release the document between shapes instead of after the full range";
}

TEST_F(RendererDriverTest, InterruptibleDocumentRedrawIgnoresFeImageShadowSentinels) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="filter">
        <feImage href="#source" />
      </filter>
      <rect id="source" x="3" y="3" width="10" height="10" fill="green" />
    </defs>
    <rect x="1" y="1" width="16" height="16" fill="red" filter="url(#filter)" />
  )svg",
                                      Vector2i(20, 20));

  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(::testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  });

  int drawPathCount = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(2);
  EXPECT_CALL(renderer, endFrame()).Times(2);
  EXPECT_CALL(renderer, drawPath(_, _)).WillRepeatedly([&](const PathShape&, const StrokeParams&) {
    ++drawPathCount;
  });

  RenderViewport viewport;
  viewport.size = Vector2d(20, 20);
  viewport.devicePixelRatio = 1.0;
  const auto neverCancel = []() { return false; };

  ASSERT_TRUE(driver.drawInterruptibly(document, viewport, Transform2d(), neverCancel));
  const int firstDrawPathCount = drawPathCount;
  ASSERT_GT(firstDrawPathCount, 0);

  drawPathCount = 0;
  EXPECT_TRUE(driver.drawInterruptibly(document, viewport, Transform2d(), neverCancel));
  EXPECT_EQ(drawPathCount, firstDrawPathCount)
      << "a lingering OffscreenFeImage shadow must not become the interruptible range sentinel";
}

TEST_F(RendererDriverTest, FilterPreparationStopsAtAggregateGraphLimit) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  std::string svg = R"svg(<defs><filter id="f"><feFlood/></filter></defs>)svg";
  for (std::size_t i = 0; i < RendererDriver::kMaximumPreparedFilterGraphs + 1; ++i) {
    svg += R"svg(<rect width="1" height="1" filter="url(#f)"/>)svg";
  }
  SVGDocument document = makeDocument(svg, Vector2i(1, 1));
  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);

  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .Times(static_cast<int>(RendererDriver::kMaximumPreparedFilterGraphs));
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.filterPreparationRejected);
  EXPECT_EQ(stats.filterPreparationAttempts, RendererDriver::kMaximumPreparedFilterGraphs);
  EXPECT_EQ(stats.preparedFilterGraphs, RendererDriver::kMaximumPreparedFilterGraphs);
  EXPECT_EQ(stats.preparedFilterNodes, RendererDriver::kMaximumPreparedFilterGraphs);
}

TEST_F(RendererDriverTest, PreparedFragmentImageKeepsFamilyReservationWithSharedPixels) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  // The fragment raster covers the feImage subregion; pin it to the 1x1 canvas so the reservation
  // matches the mock's 1x1 snapshot.
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="filter" x="0" y="0" width="1" height="1"><feImage href="#source"/></filter>
      <rect id="source" width="1" height="1" fill="red"/>
    </defs>
    <rect width="1" height="1" filter="url(#filter)"/>
  )svg",
                                      Vector2i(1, 1));
  auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  document.registry().ctx().emplace<components::ComputedFilterResourceBudget>(family);

  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(::testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  });

  std::shared_ptr<const std::vector<uint8_t>> retainedPixels;
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([&](const components::FilterGraph& graph, const std::optional<Box2d>&) {
        ASSERT_THAT(graph.nodes, SizeIs(1));
        const auto* image =
            std::get_if<components::filter_primitive::Image>(&graph.nodes[0].primitive);
        ASSERT_NE(image, nullptr);
        ASSERT_THAT(image->imageData, testing::NotNull());
        retainedPixels = image->imageData;
      });

  RendererFilterPreparationBudget cache;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(::testing::Return(&cache));
  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  ASSERT_THAT(retainedPixels, testing::NotNull());
  const std::size_t pixelBytes = retainedPixels->size();
  EXPECT_EQ(stats.preparedFilterImageBytes, pixelBytes);
  EXPECT_EQ(stats.preparedFilterMaterializationBytes, pixelBytes * 2u);
  const std::size_t retainedWithPixels =
      family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::ComputedFilter);
  ASSERT_EQ(cache.cachedImageBytes(), pixelBytes);
  cache.setCachedImageLimitForTesting(0);
  EXPECT_EQ(cache.cachedImageBytes(), 0u);
  EXPECT_EQ(family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::ComputedFilter),
            retainedWithPixels)
      << "eviction must not release pixels still held by a consumer";
  retainedPixels.reset();
  const std::size_t retainedWithoutPixels =
      family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::ComputedFilter);
  EXPECT_EQ(retainedWithPixels, retainedWithoutPixels + pixelBytes);
}

/// A texture snapshot standing in for a GPU backend's, with a chosen extent and alpha type.
class FakeTextureSnapshot final : public RendererTextureSnapshot {
public:
  /// @param dimensions Reported extent. @param alphaType Reported alpha interpretation.
  FakeTextureSnapshot(Vector2i dimensions, AlphaType alphaType)
      : dimensions_(dimensions), alphaType_(alphaType) {}

  [[nodiscard]] Vector2i dimensions() const override { return dimensions_; }
  [[nodiscard]] AlphaType alphaType() const override { return alphaType_; }

private:
  Vector2i dimensions_;
  AlphaType alphaType_;
};

/// A 1x1 element filtered by an feImage of a 1x1 fragment, so the fragment's raster window is the
/// single canvas pixel.
constexpr std::string_view kOnePixelFragmentImageSvg = R"svg(
    <defs>
      <filter id="filter" x="0" y="0" width="1" height="1"><feImage href="#source"/></filter>
      <rect id="source" width="1" height="1" fill="red"/>
    </defs>
    <rect width="1" height="1" filter="url(#filter)"/>
  )svg";

/// The feImage primitive of the single prepared graph \p graph, or null.
const components::filter_primitive::Image* SingleImagePrimitive(
    const components::FilterGraph& graph) {
  return graph.nodes.size() == 1
             ? std::get_if<components::filter_primitive::Image>(&graph.nodes[0].primitive)
             : nullptr;
}

/// A host that composites texture snapshots keeps the fragment raster as the offscreen's texture,
/// reads nothing back, and charges the texture's bytes to the frame's preparation budget and to the
/// document's computed-filter budget for as long as the texture is held.
TEST_F(RendererDriverTest, TextureCompositingHostKeepsTheFragmentRasterOnTheGpu) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(kOnePixelFragmentImageSvg, Vector2i(1, 1));
  auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  document.registry().ctx().emplace<components::ComputedFilterResourceBudget>(family);

  ON_CALL(renderer, requiresTextureSnapshotPresentation()).WillByDefault(::testing::Return(true));
  ASSERT_THAT(renderer.supportsTextureSnapshotCompositing(), testing::IsTrue())
      << "Premise: the host composites texture snapshots";
  const auto texture =
      std::make_shared<const FakeTextureSnapshot>(Vector2i(1, 1), AlphaType::Premultiplied);
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    EXPECT_CALL(*offscreen, takeSnapshot()).Times(0);
    EXPECT_CALL(*offscreen, takeSnapshotInterruptibly(_)).Times(0);
    EXPECT_CALL(*offscreen, takeTextureSnapshot()).WillOnce(::testing::Return(texture));
    return offscreen;
  });

  std::shared_ptr<const RendererTextureSnapshot> retainedTexture;
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([&](const components::FilterGraph& graph, const std::optional<Box2d>&) {
        const components::filter_primitive::Image* image = SingleImagePrimitive(graph);
        ASSERT_THAT(image, testing::NotNull());
        EXPECT_THAT(image->imageData, testing::IsNull());
        EXPECT_THAT(image->imageTexture.get(), Eq(texture.get()));
        EXPECT_THAT(
            *image,
            AllOf(Field("imageWidth", &components::filter_primitive::Image::imageWidth, 1),
                  Field("imageHeight", &components::filter_primitive::Image::imageHeight, 1)));
        retainedTexture = image->imageTexture;
      });

  RendererFilterPreparationBudget cache;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(::testing::Return(&cache));
  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  ASSERT_THAT(retainedTexture, testing::NotNull());
  constexpr std::size_t kTextureBytes = 4;
  EXPECT_THAT(stats.preparedFilterImageBytes, Eq(kTextureBytes));
  EXPECT_THAT(stats.preparedFilterMaterializationBytes, Eq(kTextureBytes * 2u));
  const std::size_t retainedWithTexture =
      family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::ComputedFilter);
  ASSERT_EQ(cache.cachedImageBytes(), kTextureBytes);
  retainedTexture.reset();
  EXPECT_EQ(family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::ComputedFilter),
            retainedWithTexture)
      << "the cache still owns the texture after the caller releases it";
  cache.setCachedImageLimitForTesting(0);
  EXPECT_EQ(cache.cachedImageBytes(), 0u);
  EXPECT_THAT(family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::ComputedFilter),
              Eq(retainedWithTexture - kTextureBytes))
      << "the texture's charge must last exactly as long as the texture is held";
}

/// Retained computed-filter bytes of \p svg once drawn on a host that keeps no prepared image: the
/// structure its filters charge, with no raster.
std::size_t FilterStructureBytes(std::string_view svg) {
  SVGDocument document = instantiateSubtree(svg, parser::SVGParser::Options(), Vector2i(1, 1));
  ::testing::NiceMock<MockRendererInterface> host;
  RendererDriver(host).draw(document);
  return document.registry().ctx().get<components::ComputedFilterResourceBudget>().retainedBytes();
}

/// A capture a texture-compositing host cannot use leaves the image empty, so it paints
/// transparent, and is never read back to the CPU instead.
TEST_F(RendererDriverTest, TextureCompositingHostLeavesAnUnusableCaptureEmpty) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  constexpr std::size_t kUnlimited = components::ComputedFilterResourceBudget::kMaximumBytes;
  // Admits the filter's structure and three bytes more, one short of the 1x1 raster.
  const std::size_t oneByteShort = FilterStructureBytes(kOnePixelFragmentImageSvg) + 3;
  struct Case {
    std::string_view name;
    std::shared_ptr<const RendererTextureSnapshot> texture;
    std::size_t budgetBytes;
  };
  const std::array<Case, 4> cases = {{
      {"failed_capture", nullptr, kUnlimited},
      {"straight_alpha",
       std::make_shared<const FakeTextureSnapshot>(Vector2i(1, 1), AlphaType::Unpremultiplied),
       kUnlimited},
      {"larger_than_reserved",
       std::make_shared<const FakeTextureSnapshot>(Vector2i(2, 2), AlphaType::Premultiplied),
       kUnlimited},
      {"over_the_document_budget",
       std::make_shared<const FakeTextureSnapshot>(Vector2i(1, 1), AlphaType::Premultiplied),
       oneByteShort},
  }};
  for (const Case& test : cases) {
    SCOPED_TRACE(test.name);
    SVGDocument document = makeDocument(kOnePixelFragmentImageSvg, Vector2i(1, 1));
    document.registry().ctx().emplace<components::ComputedFilterResourceBudget>(
        nullptr,
        components::ComputedFilterResourceBudget::Limits{.maximumBytes = test.budgetBytes});
    ::testing::NiceMock<MockRendererInterface> host;
    ON_CALL(host, requiresTextureSnapshotPresentation()).WillByDefault(::testing::Return(true));
    ON_CALL(host, createOffscreenInstance()).WillByDefault([&]() {
      auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
      EXPECT_CALL(*offscreen, takeSnapshot()).Times(0);
      EXPECT_CALL(*offscreen, takeSnapshotInterruptibly(_)).Times(0);
      EXPECT_CALL(*offscreen, takeTextureSnapshot()).WillOnce(::testing::Return(test.texture));
      return offscreen;
    });
    EXPECT_CALL(host, pushFilterLayer(_, _))
        .WillOnce([](const components::FilterGraph& graph, const std::optional<Box2d>&) {
          const components::filter_primitive::Image* image = SingleImagePrimitive(graph);
          ASSERT_THAT(image, testing::NotNull());
          EXPECT_THAT(image->imageTexture, testing::IsNull());
          EXPECT_THAT(image->imageData, testing::IsNull());
        });
    RendererDriver hostDriver(host);
    hostDriver.draw(document);
  }
}

/// A mask must not show what the content of an `feImage` could hide. When a backend draws no image
/// for the filter, the driver clears the mask itself, because the renderer does not know what is
/// missing.
TEST_F(RendererDriverTest, MissingFilterImageClearsTheMaskThatContainsIt) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  struct Case {
    std::string_view name;
    bool hasOffscreen;
    RendererBitmap snapshot;
    int clears;
  };
  const std::array<Case, 3> cases = {{
      {"complete image", true, MockRendererInterface::makeDummyBitmap(), 0},
      {"no offscreen renderer", false, RendererBitmap(), 1},
      {"failed snapshot", true, RendererBitmap(), 1},
  }};
  for (const Case& test : cases) {
    SCOPED_TRACE(test.name);
    SVGDocument document = makeDocument(R"svg(
      <defs>
        <filter id="filter" x="0" y="0" width="1" height="1"><feImage href="#source"/></filter>
        <rect id="source" width="1" height="1" fill="black"/>
        <mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="1" height="1">
          <rect width="1" height="1" fill="white"/>
          <rect width="1" height="1" filter="url(#filter)"/>
        </mask>
      </defs>
      <rect width="1" height="1" mask="url(#m)"/>
    )svg",
                                        Vector2i(1, 1));
    ::testing::NiceMock<MockRendererInterface> host;
    ON_CALL(host, createOffscreenInstance())
        .WillByDefault([&]() -> std::unique_ptr<RendererInterface> {
          if (!test.hasOffscreen) {
            return nullptr;
          }
          auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
          ON_CALL(*offscreen, takeSnapshot()).WillByDefault(::testing::Return(test.snapshot));
          return offscreen;
        });
    EXPECT_CALL(host, pushFilterLayer(_, _)).Times(1);
    EXPECT_CALL(host, pushMaskCompositeLayer(MaskComposite::Intersect)).Times(test.clears);
    RendererDriver hostDriver(host);
    hostDriver.draw(document);
  }
}

TEST_F(RendererDriverTest, PreparedFeImageCacheReusesAndInvalidatesSoftwareRaster) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(kOnePixelFragmentImageSvg, Vector2i(1, 1));
  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  int offscreenRenders = 0;
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    ++offscreenRenders;
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  });
  RendererDriver cachedDriver(renderer);

  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(1));
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(1)) << "an unchanged draw must reuse the prepared pixels";

  std::optional<SVGElement> source = document.querySelector("#source");
  ASSERT_THAT(source, testing::Optional(testing::_));
  source->setAttribute("fill", "blue");
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(2)) << "a source edit must invalidate the prepared pixels";

  document.setCanvasSize(2, 2);
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(3)) << "a changed raster scale must invalidate the cache";
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(3));

  auto& documentBudget = document.registry().ctx().get<components::ComputedFilterResourceBudget>();
  const std::size_t retainedWithCache = documentBudget.retainedBytes();
  budget.setCachedImageLimitForTesting(0);
  EXPECT_THAT(budget.cachedImageBytes(), Eq(0u));
  SVGDocument cleanDocument = makeDocument(R"svg(<rect width="1" height="1"/>)svg", Vector2i(1, 1));
  cachedDriver.draw(cleanDocument);
  EXPECT_THAT(documentBudget.retainedBytes(), Eq(retainedWithCache - 4u))
      << "pressure eviction must release the cached raster's document-family charge";
}

TEST_F(RendererDriverTest, PreparedSvgFeImageCacheTracksReferencedDocumentRevision) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs><filter id="filter"><feImage id="image" href="external.svg"/></filter></defs>
    <rect width="1" height="1" filter="url(#filter)"/>
  )svg",
                                      Vector2i(1, 1));
  SVGDocument referenced =
      makeDocument(R"svg(<rect id="source" width="1" height="1" fill="red"/>)svg", Vector2i(1, 1));
  const std::optional<SVGElement> image = document.querySelector("#image");
  ASSERT_THAT(image, testing::Optional(testing::_));
  image->entityHandle().emplace<components::LoadedSVGImageComponent>(referenced.handle());

  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  int offscreenRenders = 0;
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    ++offscreenRenders;
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  });
  RendererDriver cachedDriver(renderer);

  cachedDriver.draw(document);
  cachedDriver.draw(document);
  ASSERT_THAT(offscreenRenders, Eq(1));
  std::optional<SVGElement> source = referenced.querySelector("#source");
  ASSERT_THAT(source, testing::Optional(testing::_));
  source->setAttribute("fill", "blue");
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(2));
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(2));
}

TEST_F(RendererDriverTest, PreparedSvgFeImageUsesTheRevisionObservedAtLookupAndDraw) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs><filter id="filter"><feImage id="image" href="external.svg"/></filter></defs>
    <rect width="1" height="1" filter="url(#filter)"/>
  )svg",
                                      Vector2i(1, 1));
  SVGDocument referenced =
      makeDocument(R"svg(<rect id="source" width="1" height="1" fill="red"/>)svg", Vector2i(1, 1));
  auto source = referenced.querySelector("#source");
  ASSERT_THAT(source, testing::Optional(testing::_));
  referenced.setThreadingMode(ThreadingMode::ConcurrentDom);
  const auto image = document.querySelector("#image");
  ASSERT_THAT(image, testing::Optional(testing::_));
  image->entityHandle().emplace<components::LoadedSVGImageComponent>(referenced.handle());

  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  // These backend boundaries let an edit land deterministically before lookup or before
  // rendering on a miss. Neither callback should run under the referenced document's lock.
  bool editAtLookup = false;
  bool editAtAllocation = false;
  int offscreenRenders = 0;
  ON_CALL(renderer, requiresTextureSnapshotPresentation()).WillByDefault([&]() {
    if (editAtLookup) {
      EXPECT_THAT(referenced.handle()->currentThreadHasWriteAccess(), testing::IsFalse());
      editAtLookup = false;
      source->setAttribute("fill", "blue");
    }
    return false;
  });
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    ++offscreenRenders;
    if (editAtAllocation) {
      EXPECT_THAT(referenced.handle()->currentThreadHasWriteAccess(), testing::IsFalse());
      editAtAllocation = false;
      source->setAttribute("fill", "orange");
    }
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  });
  RendererDriver cachedDriver(renderer);
  cachedDriver.draw(document);
  cachedDriver.draw(document);
  ASSERT_EQ(offscreenRenders, 1);

  editAtLookup = true;
  cachedDriver.draw(document);
  EXPECT_THAT(editAtLookup, testing::IsFalse());
  EXPECT_EQ(offscreenRenders, 2) << "an edit before lookup must invalidate the warm raster";

  source->setAttribute("fill", "green");
  editAtAllocation = true;
  cachedDriver.draw(document);
  ASSERT_THAT(editAtAllocation, testing::IsFalse());
  const int afterEdit = offscreenRenders;
  cachedDriver.draw(document);
  EXPECT_EQ(offscreenRenders, afterEdit)
      << "the rendered raster must be keyed by the revision drawn after allocation";
}

TEST_F(RendererDriverTest, PreparedSvgFeImageReusesDistinctOccurrenceViewports) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument referenced = makeDocument(R"svg(<rect id="source" width="100%" height="100%"/>)svg");
  referenced.svgElement().removeAttribute("width");
  referenced.svgElement().removeAttribute("height");
  const auto host = [&](int extent) {
    SVGDocument document = makeDocument(R"svg(
      <defs><filter id="f" x="0" y="0" width="1" height="1">
        <feImage id="image" href="external.svg"/>
      </filter></defs>
      <rect width="100%" height="100%" filter="url(#f)"/>
    )svg",
                                        Vector2i(extent, extent));
    auto image = document.querySelector("#image");
    EXPECT_THAT(image, testing::Optional(testing::_));
    if (image) {
      image->entityHandle().emplace<components::LoadedSVGImageComponent>(referenced.handle());
    }
    return document;
  };
  SVGDocument small = host(1);
  SVGDocument large = host(2);
  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  std::vector<int> widths;
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, beginFrame(_)).WillByDefault([&](const RenderViewport& viewport) {
      widths.push_back(static_cast<int>(viewport.size.x));
    });
    ON_CALL(*offscreen, takeSnapshot()).WillByDefault([&]() {
      RendererBitmap result;
      result.dimensions = Vector2i(widths.back(), widths.back());
      result.rowBytes = static_cast<std::size_t>(widths.back()) * 4;
      result.pixels.assign(result.rowBytes * widths.back(), 255);
      return result;
    });
    return offscreen;
  });
  RendererDriver cachedDriver(renderer);
  cachedDriver.draw(small);
  cachedDriver.draw(large);
  ASSERT_THAT(widths, testing::ElementsAre(1, 2));
  cachedDriver.draw(small);
  cachedDriver.draw(large);
  EXPECT_THAT(widths, testing::ElementsAre(1, 2))
      << "renderer-driven viewport changes must not invalidate the other occurrence";
  auto source = referenced.querySelector("#source");
  ASSERT_THAT(source, testing::Optional(testing::_));
  source->setAttribute("fill", "red");
  cachedDriver.draw(small);
  cachedDriver.draw(large);
  EXPECT_THAT(widths, testing::ElementsAre(1, 2, 1, 2));
}

TEST_F(RendererDriverTest, PreparedSvgFeImageCacheDeclinesMutableNestedDocument) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs><filter id="filter"><feImage id="image" href="outer.svg"/></filter></defs>
    <rect width="1" height="1" filter="url(#filter)"/>
  )svg",
                                      Vector2i(1, 1));
  SVGDocument outer = makeDocument(
      R"svg(<image id="nested" href="child.svg" width="1" height="1"/>)svg", Vector2i(1, 1));
  SVGDocument child =
      makeDocument(R"svg(<rect id="leaf" width="1" height="1" fill="red"/>)svg", Vector2i(1, 1));
  const std::optional<SVGElement> image = document.querySelector("#image");
  const std::optional<SVGElement> nested = outer.querySelector("#nested");
  ASSERT_THAT(image, testing::Optional(testing::_));
  ASSERT_THAT(nested, testing::Optional(testing::_));
  image->entityHandle().emplace<components::LoadedSVGImageComponent>(outer.handle());
  nested->entityHandle().emplace<components::LoadedSVGImageComponent>(child.handle());

  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  int offscreenRenders = 0;
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    ++offscreenRenders;
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  });
  RendererDriver cachedDriver(renderer);

  cachedDriver.draw(document);
  cachedDriver.draw(document);
  ASSERT_THAT(offscreenRenders, Eq(2))
      << "an outer raster with a nested document must not enter the cache";
  std::optional<SVGElement> leaf = child.querySelector("#leaf");
  ASSERT_THAT(leaf, testing::Optional(testing::_));
  leaf->setAttribute("fill", "blue");
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(3))
      << "the nested source edit must reach a new prepared outer image";
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(4));
}

TEST_F(RendererDriverTest, PreparedSvgFeImageCacheDeclinesCachedNestedFeImage) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs><filter id="filter"><feImage id="outer-image" href="outer.svg"/></filter></defs>
    <rect width="1" height="1" filter="url(#filter)"/>
  )svg",
                                      Vector2i(1, 1));
  SVGDocument outer = makeDocument(R"svg(
    <defs><filter id="nested-filter"><feImage id="nested-image" href="child.svg"/></filter></defs>
    <rect width="1" height="1" filter="url(#nested-filter)"/>
  )svg",
                                   Vector2i(1, 1));
  SVGDocument child =
      makeDocument(R"svg(<rect width="1" height="1" fill="red"/>)svg", Vector2i(1, 1));
  const std::optional<SVGElement> outerImage = document.querySelector("#outer-image");
  const std::optional<SVGElement> nestedImage = outer.querySelector("#nested-image");
  ASSERT_THAT(outerImage, testing::Optional(testing::_));
  ASSERT_THAT(nestedImage, testing::Optional(testing::_));
  outerImage->entityHandle().emplace<components::LoadedSVGImageComponent>(outer.handle());
  nestedImage->entityHandle().emplace<components::LoadedSVGImageComponent>(child.handle());

  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  int outerRenders = 0;
  int innerRenders = 0;
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    ++outerRenders;
    auto outerRenderer = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*outerRenderer, takeSnapshot())
        .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
    ON_CALL(*outerRenderer, createOffscreenInstance()).WillByDefault([&]() {
      ++innerRenders;
      auto innerRenderer = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
      ON_CALL(*innerRenderer, takeSnapshot())
          .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
      return innerRenderer;
    });
    return outerRenderer;
  });
  RendererDriver cachedDriver(renderer);

  cachedDriver.draw(document);
  EXPECT_THAT(outerRenders, Eq(1));
  EXPECT_THAT(innerRenders, Eq(1));
  cachedDriver.draw(document);
  EXPECT_THAT(outerRenders, Eq(2));
  EXPECT_THAT(innerRenders, Eq(1)) << "the directly referenced nested raster remains cacheable";
  cachedDriver.draw(document);
  EXPECT_THAT(outerRenders, Eq(3))
      << "a cached nested hit must still keep its outer raster out of the cache";
  EXPECT_THAT(innerRenders, Eq(1));
}

TEST_F(RendererDriverTest, CancelledNestedDrawDoesNotPublishPreparedFeImageCacheEntries) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <rect id="inner" width="1" height="1" fill="red"/>
      <filter id="innerFilter" x="0" y="0" width="1" height="1">
        <feImage href="#inner"/>
      </filter>
      <g id="outer"><rect width="1" height="1" filter="url(#innerFilter)"/></g>
      <filter id="outerFilter" x="0" y="0" width="1" height="1">
        <feImage href="#outer"/>
      </filter>
    </defs>
    <rect width="1" height="1" filter="url(#outerFilter)"/>
  )svg",
                                      Vector2i(1, 1));
  RendererFilterPreparationBudget budget;
  ON_CALL(renderer, filterPreparationBudget()).WillByDefault(testing::Return(&budget));
  int offscreenRenders = 0;
  const auto createOffscreen = [&]() {
    ++offscreenRenders;
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, takeSnapshot())
        .WillByDefault(testing::Return(MockRendererInterface::makeDummyBitmap()));
    return offscreen;
  };
  // The outer fragment needs a second offscreen target to prepare its nested image.
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    auto outer = createOffscreen();
    ON_CALL(*outer, createOffscreenInstance()).WillByDefault(createOffscreen);
    return outer;
  });
  RendererDriver cachedDriver(renderer);
  const RenderViewport viewport{.size = Vector2d(1, 1), .devicePixelRatio = 1.0};

  for (int attempt = 1; attempt <= 2; ++attempt) {
    SCOPED_TRACE(attempt);
    const int before = offscreenRenders;
    EXPECT_THAT(cachedDriver.drawInterruptibly(document, viewport, Transform2d(),
                                               [&] { return offscreenRenders > before; }),
                testing::IsFalse());
    EXPECT_THAT(offscreenRenders, Eq(before + 2));
    EXPECT_THAT(budget.cachedImageBytes(), Eq(0u))
        << "a cancelled root draw must discard entries staged by nested drivers";
  }

  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(6));
  EXPECT_THAT(budget.cachedImageBytes(), Eq(8u));
  cachedDriver.draw(document);
  EXPECT_THAT(offscreenRenders, Eq(6)) << "only a completed draw publishes the cache entries";
  EXPECT_THAT(budget.cachedImageBytes(), Eq(8u));
}

TEST(RendererFilterPreparationBudgetTest, PreparedImageCacheKeyIncludesTheMediaEnvironment) {
  const renderer_detail::RendererFilterImageCacheKey key{};
  renderer_detail::RendererFilterImageCacheKey otherViewport;
  otherViewport.media.viewportSize = Vector2d(100.0, 100.0);
  renderer_detail::RendererFilterImageCacheKey otherSettings;
  otherSettings.media.settings.resolution = 2.0;
  EXPECT_TRUE(key.matches(key));
  EXPECT_FALSE(key.matches(otherViewport));
  EXPECT_FALSE(key.matches(otherSettings));
}

TEST(RendererFilterPreparationBudgetTest, PreparedImageCacheKeyIncludesTheNesting) {
  const renderer_detail::RendererFilterImageCacheKey key{};
  renderer_detail::RendererFilterImageCacheKey deeper;
  deeper.openOffscreenReferences = 1;
  EXPECT_TRUE(key.matches(key));
  EXPECT_FALSE(key.matches(deeper));
  EXPECT_FALSE(key.sameSubject(deeper)) << "each nesting keeps an image of its own";
}

TEST(RendererFilterPreparationBudgetTest, PreparedImageCacheEvictsUnderPressureAndDropsDeadDocs) {
  using renderer_detail::RendererFilterImageCacheKey;
  using renderer_detail::RendererFilterImageDocumentRevision;
  using renderer_detail::RendererFilterPreparedImage;
  using Access = RendererFilterPreparationBudgetTestAccess;
  RendererFilterPreparationBudget budget;
  budget.setCachedImageLimitForTesting(4);
  auto firstDocument = std::make_shared<int>(1);
  auto secondDocument = std::make_shared<int>(2);
  const auto makeKey = [](const std::shared_ptr<int>& document, std::uint64_t source) {
    RendererFilterImageDocumentRevision revision{
        .document = std::static_pointer_cast<const void>(document), .mutation = 1};
    return RendererFilterImageCacheKey{
        .host = revision, .source = revision, .sourceIdentity = source, .rasterSize = {1, 1}};
  };
  const auto prepared = [] {
    return RendererFilterPreparedImage{
        .pixels = std::make_shared<const std::vector<std::uint8_t>>(4, 0xff),
        .width = 1,
        .height = 1,
    };
  };
  const RendererFilterImageCacheKey first = makeKey(firstDocument, 1);
  const RendererFilterImageCacheKey second = makeKey(secondDocument, 2);

  Access::store(budget, first, prepared());
  ASSERT_THAT(Access::contains(budget, first), testing::IsTrue());
  Access::store(budget, second, prepared());
  EXPECT_THAT(Access::contains(budget, first), testing::IsFalse());
  ASSERT_THAT(Access::contains(budget, second), testing::IsTrue());
  EXPECT_THAT(budget.cachedImageBytes(), Eq(4u));

  std::thread destroyDocument(
      [document = std::move(secondDocument)]() mutable { document.reset(); });
  destroyDocument.join();
  budget.reset();
  EXPECT_THAT(budget.cachedImageBytes(), Eq(0u));
}

TEST_F(RendererDriverTest, LargeFeImageFragmentScalesRasterToFitPreparationBudget) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="filter" filterUnits="userSpaceOnUse" x="0" y="0" width="2048" height="2048">
        <feImage href="#source"/>
      </filter>
      <rect id="source" x="0" y="0" width="2048" height="2048" fill="green"/>
    </defs>
    <rect width="2048" height="2048" filter="url(#filter)"/>
  )svg",
                                      Vector2i(2048, 2048));

  Vector2d offscreenViewportSize = Vector2d::Zero();
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, beginFrame(_)).WillByDefault([&](const RenderViewport& viewport) {
      offscreenViewportSize = viewport.size;
    });
    ON_CALL(*offscreen, takeSnapshot()).WillByDefault([&]() {
      const Vector2i dims(static_cast<int>(offscreenViewportSize.x),
                          static_cast<int>(offscreenViewportSize.y));
      RendererBitmap bitmap;
      bitmap.dimensions = dims;
      bitmap.rowBytes = static_cast<std::size_t>(dims.x) * 4u;
      bitmap.pixels.assign(bitmap.rowBytes * static_cast<std::size_t>(dims.y), 0xff);
      return bitmap;
    });
    return offscreen;
  });

  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([](const components::FilterGraph& graph, const std::optional<Box2d>&) {
        const components::filter_primitive::Image* image = SingleImagePrimitive(graph);
        ASSERT_THAT(image, testing::NotNull());
        EXPECT_THAT(image->imageWidth, Eq(1024));
        EXPECT_THAT(image->imageHeight, Eq(1024));
        ASSERT_THAT(image->fragmentUserFromPixel, testing::Optional(testing::_));
        const Vector2d mappedCorner =
            image->fragmentUserFromPixel->transformPosition(Vector2d(1024.0, 1024.0));
        EXPECT_THAT(mappedCorner.x, testing::DoubleNear(2048.0, 1e-3));
        EXPECT_THAT(mappedCorner.y, testing::DoubleNear(2048.0, 1e-3));
      });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_THAT(stats.filterPreparationRejected, testing::IsFalse());
  EXPECT_THAT(stats.preparedFilterImageBytes,
              Eq(RendererFilterPreparationBudget::kMaximumImageBytes));
}

TEST_F(RendererDriverTest, LargeFeImageExternalSvgScalesRasterToFitPreparationBudget) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="filter" filterUnits="userSpaceOnUse" x="0" y="0" width="2048" height="2048">
        <feImage href="data:image/svg+xml,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22 viewBox=%220 0 100 100%22%3E%3Crect width=%22100%22 height=%22100%22 fill=%22blue%22/%3E%3C/svg%3E"
                 x="0" y="0" width="2048" height="2048"/>
      </filter>
    </defs>
    <rect width="2048" height="2048" filter="url(#filter)"/>
  )svg",
                                      Vector2i(2048, 2048));

  Vector2d offscreenViewportSize = Vector2d::Zero();
  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([&]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    ON_CALL(*offscreen, beginFrame(_)).WillByDefault([&](const RenderViewport& viewport) {
      offscreenViewportSize = viewport.size;
    });
    ON_CALL(*offscreen, takeSnapshot()).WillByDefault([&]() {
      const Vector2i dims(static_cast<int>(offscreenViewportSize.x),
                          static_cast<int>(offscreenViewportSize.y));
      RendererBitmap bitmap;
      bitmap.dimensions = dims;
      bitmap.rowBytes = static_cast<std::size_t>(dims.x) * 4u;
      bitmap.pixels.assign(bitmap.rowBytes * static_cast<std::size_t>(dims.y), 0xff);
      return bitmap;
    });
    return offscreen;
  });

  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([](const components::FilterGraph& graph, const std::optional<Box2d>&) {
        const components::filter_primitive::Image* image = SingleImagePrimitive(graph);
        ASSERT_THAT(image, testing::NotNull());
        EXPECT_THAT(image->imageWidth, Eq(1024));
        EXPECT_THAT(image->imageHeight, Eq(1024));
      });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_THAT(stats.filterPreparationRejected, testing::IsFalse());
  EXPECT_THAT(stats.preparedFilterImageBytes,
              Eq(RendererFilterPreparationBudget::kMaximumImageBytes));
}

TEST_F(RendererDriverTest, MultipleLargeFeImagesSharePreparationBudgetWithoutStarvation) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="filter" filterUnits="userSpaceOnUse" x="0" y="0" width="2048" height="2048">
        <feImage href="#source" result="a"/>
        <feImage href="data:image/svg+xml,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22 viewBox=%220 0 100 100%22%3E%3Crect width=%22100%22 height=%22100%22 fill=%22blue%22/%3E%3C/svg%3E"
                 x="0" y="0" width="2048" height="2048" result="b"/>
        <feComposite in="b" in2="a" operator="over"/>
      </filter>
      <rect id="source" x="0" y="0" width="2048" height="2048" fill="green"/>
    </defs>
    <rect width="2048" height="2048" filter="url(#filter)"/>
  )svg",
                                      Vector2i(2048, 2048));

  ON_CALL(renderer, createOffscreenInstance()).WillByDefault([]() {
    auto offscreen = std::make_unique<::testing::NiceMock<MockRendererInterface>>();
    auto viewportSize = std::make_shared<Vector2d>(Vector2d::Zero());
    ON_CALL(*offscreen, beginFrame(_)).WillByDefault([viewportSize](const RenderViewport& vp) {
      *viewportSize = vp.size;
    });
    ON_CALL(*offscreen, takeSnapshot()).WillByDefault([viewportSize]() {
      const Vector2i dims(static_cast<int>(viewportSize->x), static_cast<int>(viewportSize->y));
      RendererBitmap bitmap;
      bitmap.dimensions = dims;
      bitmap.rowBytes = static_cast<std::size_t>(dims.x) * 4u;
      bitmap.pixels.assign(bitmap.rowBytes * static_cast<std::size_t>(dims.y), 0xff);
      return bitmap;
    });
    return offscreen;
  });

  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([](const components::FilterGraph& graph, const std::optional<Box2d>&) {
        ASSERT_THAT(graph.nodes, SizeIs(3));
        const auto* first =
            std::get_if<components::filter_primitive::Image>(&graph.nodes[0].primitive);
        const auto* second =
            std::get_if<components::filter_primitive::Image>(&graph.nodes[1].primitive);
        ASSERT_THAT(first, testing::NotNull());
        ASSERT_THAT(second, testing::NotNull());
        EXPECT_THAT(first->hasPreparedImage(), testing::IsTrue());
        EXPECT_THAT(second->hasPreparedImage(), testing::IsTrue());
        EXPECT_THAT(first->preparedImageBytes() + second->preparedImageBytes(),
                    testing::Le(RendererFilterPreparationBudget::kMaximumImageBytes));
      });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_THAT(stats.filterPreparationRejected, testing::IsFalse());
  EXPECT_THAT(stats.preparedFilterImageBytes, testing::Gt(0u));
  EXPECT_THAT(stats.preparedFilterImageBytes,
              testing::Le(RendererFilterPreparationBudget::kMaximumImageBytes));
}

TEST_F(RendererDriverTest, DegenerateZeroSizeExternalSvgFeImageDoesNotPoisonFrameBudget) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="zero" filterUnits="userSpaceOnUse" x="0" y="0" width="16" height="16">
        <feImage href="data:image/svg+xml,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22 width=%220%22 height=%220%22/%3E"
                 x="0" y="0" width="0" height="0"/>
      </filter>
      <filter id="valid" filterUnits="userSpaceOnUse" x="0" y="0" width="16" height="16">
        <feFlood flood-color="green"/>
      </filter>
    </defs>
    <rect width="16" height="16" filter="url(#zero)"/>
    <rect width="16" height="16" filter="url(#valid)"/>
  )svg",
                                      Vector2i(16, 16));

  EXPECT_CALL(renderer, pushFilterLayer(_, _)).Times(2);

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_THAT(stats.filterPreparationRejected, testing::IsFalse());
  EXPECT_THAT(stats.preparedFilterImageBytes, Eq(0u));
}

TEST_F(RendererDriverTest, DrawEntityRangeConvertsCssFilterFunctionsToFilterGraph) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <rect x="10" y="20" width="40" height="10" fill="red" />
  )svg",
                                      Vector2i(200, 100));

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  ASSERT_FALSE(warnings.hasWarnings());

  Entity rectEntity = entt::null;
  for (auto view = document.registry().view<components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (instance.dataHandle(document.registry()).all_of<components::ComputedPathComponent>()) {
      rectEntity = entity;
      break;
    }
  }

  ASSERT_TRUE(rectEntity != entt::null);

  auto& instance = document.registry().get<components::RenderingInstanceComponent>(rectEntity);
  auto& style = document.registry().get<components::ComputedStyleComponent>(rectEntity);
  ASSERT_THAT(style.properties(), testing::NotNull());

  // Stored records are immutable; the test replaces this one with a recolored copy.
  const css::Specificity inlineSpecificity = css::Specificity::FromABC(1, 0, 0);
  auto recolored = std::make_shared<components::ComputedStyle>(*style.style);
  recolored->properties.color.set(css::Color(css::RGBA(12, 34, 56, 255)), inlineSpecificity);
  style.style = std::move(recolored);

  FilterEffect::DropShadow shadow;
  shadow.offsetX = Lengthd(3.0, Lengthd::Unit::Px);
  shadow.offsetY = Lengthd(4.0, Lengthd::Unit::Px);
  shadow.stdDeviation = Lengthd(5.0, Lengthd::Unit::Px);
  shadow.color = css::Color(css::Color::CurrentColor{});

  instance.resolvedFilter = std::vector<FilterEffect>{
      FilterEffect(
          FilterEffect::Blur{Lengthd(2.0, Lengthd::Unit::Px), Lengthd(3.0, Lengthd::Unit::Px)}),
      FilterEffect(FilterEffect::HueRotate{90.0}),
      FilterEffect(FilterEffect::Brightness{1.25}),
      FilterEffect(FilterEffect::Contrast{0.5}),
      FilterEffect(FilterEffect::Grayscale{0.25}),
      FilterEffect(FilterEffect::Invert{0.2}),
      FilterEffect(FilterEffect::FilterOpacity{0.4}),
      FilterEffect(FilterEffect::Saturate{0.3}),
      FilterEffect(FilterEffect::Sepia{0.6}),
      FilterEffect(shadow),
  };

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([&](const components::FilterGraph& filterGraph,
                    const std::optional<Box2d>& filterRegion) {
        EXPECT_FALSE(filterRegion.has_value());
        EXPECT_EQ(filterGraph.colorInterpolationFilters, ColorInterpolationFilters::SRGB);
        ASSERT_EQ(filterGraph.nodes.size(), 10u);

        const auto* blur = std::get_if<components::filter_primitive::GaussianBlur>(
            &filterGraph.nodes[0].primitive);
        ASSERT_NE(blur, nullptr);
        EXPECT_DOUBLE_EQ(blur->stdDeviationX, 2.0);
        EXPECT_DOUBLE_EQ(blur->stdDeviationY, 3.0);

        const auto* hue =
            std::get_if<components::filter_primitive::ColorMatrix>(&filterGraph.nodes[1].primitive);
        ASSERT_NE(hue, nullptr);
        EXPECT_EQ(hue->type, components::filter_primitive::ColorMatrix::Type::HueRotate);
        EXPECT_THAT(hue->values, testing::ElementsAre(90.0));

        const auto* brightness = std::get_if<components::filter_primitive::ComponentTransfer>(
            &filterGraph.nodes[2].primitive);
        ASSERT_NE(brightness, nullptr);
        EXPECT_EQ(brightness->funcR.type,
                  components::filter_primitive::ComponentTransfer::FuncType::Linear);
        EXPECT_DOUBLE_EQ(brightness->funcR.slope, 1.25);
        EXPECT_DOUBLE_EQ(brightness->funcR.intercept, 0.0);

        const auto* contrast = std::get_if<components::filter_primitive::ComponentTransfer>(
            &filterGraph.nodes[3].primitive);
        ASSERT_NE(contrast, nullptr);
        EXPECT_DOUBLE_EQ(contrast->funcR.slope, 0.5);
        EXPECT_DOUBLE_EQ(contrast->funcR.intercept, 0.25);

        const auto* grayscale =
            std::get_if<components::filter_primitive::ColorMatrix>(&filterGraph.nodes[4].primitive);
        ASSERT_NE(grayscale, nullptr);
        EXPECT_EQ(grayscale->type, components::filter_primitive::ColorMatrix::Type::Saturate);
        EXPECT_THAT(grayscale->values, testing::ElementsAre(0.75));

        const auto* invert = std::get_if<components::filter_primitive::ComponentTransfer>(
            &filterGraph.nodes[5].primitive);
        ASSERT_NE(invert, nullptr);
        EXPECT_EQ(invert->funcR.type,
                  components::filter_primitive::ComponentTransfer::FuncType::Table);
        EXPECT_THAT(invert->funcR.tableValues, testing::ElementsAre(0.2, 0.8));

        const auto* filterOpacity = std::get_if<components::filter_primitive::ComponentTransfer>(
            &filterGraph.nodes[6].primitive);
        ASSERT_NE(filterOpacity, nullptr);
        EXPECT_DOUBLE_EQ(filterOpacity->funcA.slope, 0.4);
        EXPECT_DOUBLE_EQ(filterOpacity->funcA.intercept, 0.0);

        const auto* saturate =
            std::get_if<components::filter_primitive::ColorMatrix>(&filterGraph.nodes[7].primitive);
        ASSERT_NE(saturate, nullptr);
        EXPECT_EQ(saturate->type, components::filter_primitive::ColorMatrix::Type::Saturate);
        EXPECT_THAT(saturate->values, testing::ElementsAre(0.3));

        const auto* sepia =
            std::get_if<components::filter_primitive::ColorMatrix>(&filterGraph.nodes[8].primitive);
        ASSERT_NE(sepia, nullptr);
        EXPECT_EQ(sepia->type, components::filter_primitive::ColorMatrix::Type::Matrix);
        ASSERT_EQ(sepia->values.size(), 20u);

        const auto* dropShadow =
            std::get_if<components::filter_primitive::DropShadow>(&filterGraph.nodes[9].primitive);
        ASSERT_NE(dropShadow, nullptr);
        EXPECT_DOUBLE_EQ(dropShadow->dx, 3.0);
        EXPECT_DOUBLE_EQ(dropShadow->dy, 4.0);
        EXPECT_DOUBLE_EQ(dropShadow->stdDeviationX, 5.0);
        EXPECT_DOUBLE_EQ(dropShadow->stdDeviationY, 5.0);
        EXPECT_EQ(dropShadow->floodColor, css::Color(css::RGBA(12, 34, 56, 255)));
        EXPECT_DOUBLE_EQ(dropShadow->floodOpacity, 1.0);
      });
  EXPECT_CALL(renderer, popFilterLayer()).Times(1);

  RenderViewport viewport;
  viewport.size = Vector2d(200, 100);
  viewport.devicePixelRatio = 1.0;

  driver.drawEntityRange(document.registry(), rectEntity, rectEntity, viewport, Transform2d());
}

TEST_F(RendererDriverTest, DrawEntityRangeUsesResolvedFilterReferenceObjectBoundingBoxRegion) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <rect x="10" y="20" width="40" height="10" fill="red" />
  )svg",
                                      Vector2i(200, 100));

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  ASSERT_FALSE(warnings.hasWarnings());

  Entity rectEntity = entt::null;
  for (auto view = document.registry().view<components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (instance.dataHandle(document.registry()).all_of<components::ComputedPathComponent>()) {
      rectEntity = entity;
      break;
    }
  }
  ASSERT_TRUE(rectEntity != entt::null);

  Entity filterEntity = document.registry().create();
  components::ComputedFilterComponent computedFilter;
  computedFilter.x = Lengthd(-0.25, Lengthd::Unit::None);
  computedFilter.y = Lengthd(-0.5, Lengthd::Unit::None);
  computedFilter.width = Lengthd(1.5, Lengthd::Unit::None);
  computedFilter.height = Lengthd(2.0, Lengthd::Unit::None);
  computedFilter.filterUnits = FilterUnits::ObjectBoundingBox;
  computedFilter.primitiveUnits = PrimitiveUnits::ObjectBoundingBox;
  computedFilter.filterGraph.primitiveUnits = PrimitiveUnits::ObjectBoundingBox;
  components::FilterNode blurNode;
  blurNode.primitive = components::filter_primitive::GaussianBlur{
      .stdDeviationX = 1.0,
      .stdDeviationY = 2.0,
  };
  blurNode.inputs.push_back(components::FilterInput{});
  computedFilter.filterGraph.nodes.push_back(std::move(blurNode));
  document.registry().emplace<components::ComputedFilterComponent>(filterEntity,
                                                                   std::move(computedFilter));

  auto& instance = document.registry().get<components::RenderingInstanceComponent>(rectEntity);
  instance.resolvedFilter = ResolvedReference{EntityHandle(document.registry(), filterEntity)};

  std::vector<Transform2d> transforms;
  const Transform2d baseTransform = Transform2d::Translate(Vector2d(3, 4));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_))
      .Times(AtLeast(1))
      .WillRepeatedly([&](const Transform2d& transform) { transforms.push_back(transform); });
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([&](const components::FilterGraph& filterGraph,
                    const std::optional<Box2d>& filterRegion) {
        ASSERT_TRUE(filterRegion.has_value());
        EXPECT_NEAR(filterRegion->topLeft.x, 0.0, 1e-6);
        EXPECT_NEAR(filterRegion->topLeft.y, 15.0, 1e-6);
        EXPECT_NEAR(filterRegion->width(), 60.0, 1e-6);
        EXPECT_NEAR(filterRegion->height(), 20.0, 1e-6);

        ASSERT_TRUE(filterGraph.elementBoundingBox.has_value());
        EXPECT_NEAR(filterGraph.elementBoundingBox->topLeft.x, 10.0, 1e-6);
        EXPECT_NEAR(filterGraph.elementBoundingBox->topLeft.y, 20.0, 1e-6);
        EXPECT_NEAR(filterGraph.elementBoundingBox->width(), 40.0, 1e-6);
        EXPECT_NEAR(filterGraph.elementBoundingBox->height(), 10.0, 1e-6);
        EXPECT_NEAR(filterGraph.userToPixelScale.x, 1.0, 1e-6);
        EXPECT_NEAR(filterGraph.userToPixelScale.y, 1.0, 1e-6);
      });
  EXPECT_CALL(renderer, popFilterLayer()).Times(1);

  RenderViewport viewport;
  viewport.size = Vector2d(200, 100);
  viewport.devicePixelRatio = 1.0;

  driver.drawEntityRange(document.registry(), rectEntity, rectEntity, viewport, baseTransform);

  EXPECT_THAT(transforms, testing::Contains(TransformNear(baseTransform, 1e-6)));
}

TEST_F(RendererDriverTest, DrawPreservesDegenerateShapeObjectBoundingBoxForFilterPrimitives) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="offset" x="0" y="0" width="100" height="100"
              filterUnits="userSpaceOnUse" primitiveUnits="objectBoundingBox">
        <feOffset dx="0.5" />
      </filter>
    </defs>
    <line x1="10" y1="20" x2="50" y2="20" stroke="red" filter="url(#offset)" />
  )svg",
                                      Vector2i(100, 100));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(1);
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce(
          [](const components::FilterGraph& filterGraph, const std::optional<Box2d>& filterRegion) {
            ASSERT_TRUE(filterRegion.has_value());
            EXPECT_EQ(*filterRegion, Box2d::FromXYWH(0.0, 0.0, 100.0, 100.0));
            ASSERT_TRUE(filterGraph.elementBoundingBox.has_value());
            EXPECT_EQ(*filterGraph.elementBoundingBox, Box2d::FromXYWH(10.0, 20.0, 40.0, 0.0));
          });
  EXPECT_CALL(renderer, popFilterLayer()).Times(1);

  driver.draw(document);
}

TEST_F(RendererDriverTest, DrawConvertsTextClipChildrenToPlacedGlyphOutlines) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <clipPath id="clip" clip-rule="evenodd">
        <text x="20" y="80" font-family="Noto Sans" font-size="48">AB</text>
      </clipPath>
    </defs>
    <rect width="100" height="100" fill="green" clip-path="url(#clip)" />
  )svg",
                                      Vector2i(100, 100));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(1);
  EXPECT_CALL(renderer, pushClip(_)).WillOnce([](const ResolvedClip& clip) {
    ASSERT_THAT(clip.clipPaths, SizeIs(2));
    for (const ClipPathShape& glyph : clip.clipPaths) {
      EXPECT_FALSE(glyph.path.empty());
      EXPECT_EQ(glyph.fillRule, FillRule::EvenOdd);
    }
  });
  EXPECT_CALL(renderer, popClip()).Times(1);

  driver.draw(document);
}

TEST_F(RendererDriverTest, DrawGroupsTheGlyphsOfATextChildWithItsOwnClip) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <clipPath id="inner">
        <rect x="20" y="20" width="60" height="60" />
      </clipPath>
      <clipPath id="outer">
        <text x="20" y="80" font-family="Noto Sans" font-size="48"
              clip-path="url(#inner)">AB</text>
      </clipPath>
    </defs>
    <rect width="100" height="100" fill="green" clip-path="url(#outer)" />
  )svg",
                                      Vector2i(100, 100));

  EXPECT_CALL(renderer, pushClip(_)).WillOnce([](const ResolvedClip& clip) {
    // The clip of the text, its two glyphs, and the marker that makes them a group.
    const auto shape = [](int layer, bool isEmpty, std::size_t groupPathCount) {
      return AllOf(
          Field("layer", &ClipPathShape::layer, layer),
          Field("path", &ClipPathShape::path, ::testing::Property("empty", &Path::empty, isEmpty)),
          Field("groupPathCount", &ClipPathShape::groupPathCount, groupPathCount));
    };
    EXPECT_THAT(clip.clipPaths, ElementsAre(shape(1, false, 0), shape(1, false, 0),
                                            shape(1, false, 0), shape(0, true, 2)));
  });

  driver.draw(document);
}

/// The clip of a `<use>` of one shape needs no group, which would cost another mask.
TEST_F(RendererDriverTest, DrawMakesNoGroupForAUseOfOneShapeWithItsOwnClip) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <clipPath id="inner"><rect x="20" y="20" width="60" height="60" /></clipPath>
      <rect id="shape" width="50" height="50" />
      <clipPath id="outer"><use href="#shape" clip-path="url(#inner)" /></clipPath>
    </defs>
    <rect width="100" height="100" fill="green" clip-path="url(#outer)" />
  )svg",
                                      Vector2i(100, 100));

  EXPECT_CALL(renderer, pushClip(_)).WillOnce([](const ResolvedClip& clip) {
    const auto shape = [](int layer, const Box2d& bounds) {
      return AllOf(
          Field("layer", &ClipPathShape::layer, layer),
          Field("path", &ClipPathShape::path, ::testing::Property("bounds", &Path::bounds, bounds)),
          Field("groupPathCount", &ClipPathShape::groupPathCount, 0u));
    };
    EXPECT_THAT(clip.clipPaths, ElementsAre(shape(1, Box2d({20, 20}, {80, 80})),
                                            shape(0, Box2d({0, 0}, {50, 50}))));
  });

  driver.draw(document);
}

TEST_F(RendererDriverTest, DrawUsesTextObjectBoundingBoxForClipPathUnits) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <clipPath id="clip" clipPathUnits="objectBoundingBox">
        <rect x="0.2" y="0.2" width="0.6" height="0.6" />
      </clipPath>
    </defs>
    <text x="100" y="100" text-anchor="middle" font-family="Noto Sans" font-size="64"
          clip-path="url(#clip)">Text</text>
  )svg",
                                      Vector2i(200, 200));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _)).Times(1);
  EXPECT_CALL(renderer, pushClip(_)).WillOnce([](const ResolvedClip& clip) {
    EXPECT_FALSE(clip.clipPaths.empty());
    EXPECT_GT(std::abs(clip.clipPathUnitsTransform.data[0]), 1.0);
    EXPECT_GT(std::abs(clip.clipPathUnitsTransform.data[3]), 1.0);
  });
  EXPECT_CALL(renderer, popClip()).Times(1);

  driver.draw(document);
}

TEST_F(RendererDriverTest, DrawUsesTextObjectBoundingBoxForFilterRegion) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <filter id="flood" x="0" y="0" width="1" height="1"
              primitiveUnits="objectBoundingBox">
        <feFlood flood-color="green" />
      </filter>
    </defs>
    <text x="100" y="100" text-anchor="middle" font-family="Noto Sans" font-size="64"
          filter="url(#flood)">Text</text>
  )svg",
                                      Vector2i(200, 200));

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _)).Times(1);
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce(
          [](const components::FilterGraph& filterGraph, const std::optional<Box2d>& filterRegion) {
            ASSERT_TRUE(filterRegion.has_value());
            EXPECT_FALSE(filterRegion->isEmpty());
            ASSERT_TRUE(filterGraph.elementBoundingBox.has_value());
            EXPECT_EQ(*filterRegion, *filterGraph.elementBoundingBox);
            EXPECT_GT(filterRegion->width(), 100.0);
            EXPECT_GT(filterRegion->height(), 50.0);
          });
  EXPECT_CALL(renderer, popFilterLayer()).Times(1);

  driver.draw(document);
}

/// The span of \p text whose content is exactly \p spanText, or nullptr when no span matches.
/// A span whose range does not lie within its own text fails the test rather than reading out of
/// bounds, which `substr` would do by throwing in a build that has no exceptions.
const components::ComputedTextComponent::TextSpan* FindSpanWithText(
    const components::ComputedTextComponent& text, std::string_view spanText) {
  for (const auto& span : text.spans) {
    const std::string_view spanSource(span.text);
    if (span.start > span.end || span.end > spanSource.size()) {
      ADD_FAILURE() << "Span range [" << span.start << ", " << span.end << ") is outside its "
                    << spanSource.size() << "-byte text";
      continue;
    }

    if (spanSource.substr(span.start, span.end - span.start) == spanText) {
      return &span;
    }
  }

  return nullptr;
}

TEST_F(RendererDriverTest, TextOpacityIsOwnedByTheLayerOfTheElementThatDeclaresIt) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  struct Case {
    std::string_view name;
    std::string_view markup;
    /// Product of the `opacity` of every text content element below the element whose isolated
    /// layer paints the span.
    double spanOpacity;
    /// Opacity of every isolated layer the driver pushes, in push order.
    std::vector<double> layerOpacities;
  };

  const std::vector<Case> kCases = {
      {"text opacity",
       R"svg(<text x="10" y="60" font-family="sans-serif" font-size="48"
                   opacity="0.5">S</text>)svg",
       1.0,
       {0.5}},
      {"text opacity with span wrapper",
       R"svg(<text x="10" y="60" font-family="sans-serif" font-size="48" opacity="0.5">
              <tspan>S</tspan></text>)svg",
       1.0,
       {0.5}},
      {"nested span opacity",
       R"svg(<text x="10" y="60" font-family="sans-serif" font-size="48">
              <tspan opacity="0.5"><tspan opacity="0.5">S</tspan></tspan></text>)svg",
       0.25,
       {}},
      {"text opacity above span opacity",
       R"svg(<text x="10" y="60" font-family="sans-serif" font-size="48" opacity="0.5">
              <tspan opacity="0.5">S</tspan></text>)svg",
       0.5,
       {0.5}},
      {"span opacity with its own effect layer",
       R"svg(<defs><clipPath id="clip"><rect width="200" height="200"/></clipPath></defs>
             <text x="10" y="60" font-family="sans-serif" font-size="48">
              <tspan opacity="0.5" clip-path="url(#clip)">S</tspan></text>)svg",
       1.0,
       {0.5}},
  };

  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.name);

    ::testing::NiceMock<MockRendererInterface> caseRenderer;
    RendererDriver caseDriver{caseRenderer};
    SVGDocument document = makeDocument(testCase.markup, Vector2i(200, 200));

    std::vector<double> layerOpacities;
    std::optional<double> spanOpacity;
    ON_CALL(caseRenderer, pushIsolatedLayer(_, _)).WillByDefault([&](double opacity, MixBlendMode) {
      layerOpacities.push_back(opacity);
    });
    ON_CALL(caseRenderer, drawText(_, _, _))
        .WillByDefault(
            [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
              if (const auto* span = FindSpanWithText(text, "S")) {
                spanOpacity = span->opacity;
              }
            });

    caseDriver.draw(document);

    EXPECT_THAT(spanOpacity, ::testing::Optional(::testing::DoubleEq(testCase.spanOpacity)));
    EXPECT_THAT(layerOpacities,
                ::testing::Pointwise(::testing::DoubleEq(), testCase.layerOpacities));
  }
}

TEST_F(RendererDriverTest, EffectSpansResolveStylesOncePerTextElement) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  std::string body =
      R"svg(<defs><clipPath id="clip"><rect width="200" height="200"/></clipPath></defs>
                         <text x="10" y="60" font-family="sans-serif" font-size="48">)svg";
  for (int span = 0; span < 12; ++span) {
    body += R"svg(<tspan clip-path="url(#clip)">S</tspan>)svg";
  }
  body += "</text>";
  SVGDocument document = makeDocument(body, Vector2i(200, 200));

  driver.draw(document);

  EXPECT_EQ(driver.textPreparationStatsForTesting().fullElementStylePasses, 1u);
  EXPECT_EQ(driver.textPreparationStatsForTesting().spanStyleVisits, 13u);
  driver.draw(document);
  EXPECT_EQ(driver.textPreparationStatsForTesting().fullElementStylePasses, 2u);
  EXPECT_EQ(driver.textPreparationStatsForTesting().spanStyleVisits, 26u);
}

TEST_F(RendererDriverTest, TextSpansShareOneFontFamilyListPerStyle) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Each text node, and each empty child element, becomes a span, and every one of them takes the
  // text's font-family list, by inheritance for the children. The spans of the text element hold
  // one copy of that list between them, however many spans the text has. A tspan that sets its
  // own font-family keeps its own list.
  constexpr int kTextNodeCount = 200;
  constexpr std::size_t kFamilyCount = 1000;
  std::string content;
  for (int node = 0; node < kTextNodeCount; ++node) {
    content += "l<tspan/>";
  }
  content += R"svg(<tspan font-family="b">l</tspan>)svg";
  std::string families;
  for (std::size_t family = 0; family < kFamilyCount; ++family) {
    families += family == 0 ? "a" : ", a";
  }
  SVGDocument document = makeDocument(R"svg(<text x="10" y="60" font-size="12" font-family=")svg" +
                                          families + R"svg(">)svg" + content + "</text>",
                                      Vector2i(200, 200));

  std::size_t spanCount = 0;
  std::size_t retainedFamilyBytes = 0;
  std::vector<std::vector<RcString>> singleFamilyLists;
  ON_CALL(renderer, drawText(_, _, _))
      .WillByDefault([&](Registry&, const components::ComputedTextComponent& text,
                         const TextParams&) {
        std::vector<const RcString*> lists;
        for (const auto& span : text.spans) {
          ++spanCount;
          const std::span<const RcString> list = span.fontFamilyList();
          if (list.size() == 1) {
            singleFamilyLists.emplace_back(list.begin(), list.end());
          }
          if (!list.empty() && std::find(lists.begin(), lists.end(), list.data()) == lists.end()) {
            lists.push_back(list.data());
            retainedFamilyBytes += list.size_bytes();
          }
        }
      });

  driver.draw(document);

  ASSERT_GE(spanCount, static_cast<std::size_t>(kTextNodeCount));
  EXPECT_THAT(singleFamilyLists, testing::ElementsAre(testing::ElementsAre(RcString("b"))));
  EXPECT_EQ(retainedFamilyBytes, (kFamilyCount + 1) * sizeof(RcString));
}

TEST_F(RendererDriverTest, TextSpansShareOneResolvedDashListPerStyle) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Each text node, and each empty child element, becomes a span, and every one of them takes the
  // text's dash list, by inheritance for the children. The spans hold one resolved copy of that
  // list between them, so the retained dash payload stays at one list however many spans the text
  // has.
  constexpr int kTextNodeCount = 200;
  constexpr std::size_t kDashCount = 1000;
  std::string content;
  for (int node = 0; node < kTextNodeCount; ++node) {
    content += "l<tspan/>";
  }
  std::string dashes;
  for (std::size_t dash = 0; dash < kDashCount; ++dash) {
    dashes += "1 ";
  }
  SVGDocument document = makeDocument(
      R"svg(<text x="10" y="60" font-family="sans-serif" font-size="12" stroke="black" stroke-dasharray=")svg" +
          dashes + R"svg(">)svg" + content + "</text>",
      Vector2i(200, 200));

  std::size_t spanCount = 0;
  std::size_t retainedDashBytes = 0;
  ON_CALL(renderer, drawText(_, _, _))
      .WillByDefault(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            std::vector<const double*> lists;
            for (const auto& span : text.spans) {
              ++spanCount;
              const std::span<const double> lengths = span.strokeDashLengths();
              if (!lengths.empty() &&
                  std::find(lists.begin(), lists.end(), lengths.data()) == lists.end()) {
                lists.push_back(lengths.data());
                retainedDashBytes += lengths.size_bytes();
              }
            }
          });

  driver.draw(document);

  ASSERT_GE(spanCount, static_cast<std::size_t>(kTextNodeCount));
  EXPECT_EQ(retainedDashBytes, kDashCount * sizeof(double));
}

TEST_F(RendererDriverTest, FilteredTextSpansBoundObjectBoxWorkPerRoot) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr int kSpanCount = 16;
  std::string body = R"svg(
    <defs><filter id="f" filterUnits="objectBoundingBox"><feFlood/></filter></defs>
    <text x="10" y="60" font-family="sans-serif" font-size="20">)svg";
  for (int span = 0; span < kSpanCount; ++span) {
    body += R"svg(<tspan filter="url(#f)">S</tspan>)svg";
  }
  body += "</text>";
  SVGDocument document = makeDocument(body, Vector2i(400, 100));

  EXPECT_CALL(renderer, pushFilterLayer(_, _)).Times(kSpanCount);
  driver.draw(document);

  const auto& textEngine = document.registry().ctx().get<TextEngine>();
  EXPECT_EQ(textEngine.objectBoundingBoxSpanVisitsForTesting(),
            static_cast<std::size_t>(kSpanCount));
}

TEST_F(RendererDriverTest, NestedTextSpanObjectBoxesIncludeOnlyTheirSubtrees) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <text x="10" y="60" font-family="sans-serif" font-size="20"><tspan id="outer">A<tspan
      id="inner">B</tspan></tspan><tspan id="sibling" x="200">C</tspan><tspan
      id="empty"/></text>
  )svg",
                                      Vector2i(400, 100));

  driver.draw(document);

  const auto outerElement = document.querySelector("#outer");
  const auto innerElement = document.querySelector("#inner");
  const auto siblingElement = document.querySelector("#sibling");
  const auto emptyElement = document.querySelector("#empty");
  ASSERT_THAT(outerElement, ::testing::Optional(_));
  ASSERT_THAT(innerElement, ::testing::Optional(_));
  ASSERT_THAT(siblingElement, ::testing::Optional(_));
  ASSERT_THAT(emptyElement, ::testing::Optional(_));

  const auto& textEngine = document.registry().ctx().get<TextEngine>();
  const Box2d outer = textEngine.computedObjectBoundingBox(outerElement->unsafeEntityHandle());
  const Box2d inner = textEngine.computedObjectBoundingBox(innerElement->unsafeEntityHandle());
  const Box2d sibling = textEngine.computedObjectBoundingBox(siblingElement->unsafeEntityHandle());
  EXPECT_LT(outer.topLeft.x, inner.topLeft.x);
  EXPECT_EQ(outer.bottomRight.x, inner.bottomRight.x);
  EXPECT_LT(outer.bottomRight.x, sibling.topLeft.x);
  EXPECT_EQ(textEngine.computedObjectBoundingBox(emptyElement->unsafeEntityHandle()), Box2d());
}

TEST_F(RendererDriverTest, PatternFilledEffectSpansPreserveOuterTextPreparation) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  std::string body = R"svg(
    <defs>
      <pattern id="tile" width="8" height="8" patternUnits="userSpaceOnUse">
        <rect width="8" height="8" fill="red"/>
      </pattern>
      <clipPath id="clip"><rect width="200" height="200"/></clipPath>
    </defs>
    <text x="10" y="60" font-family="sans-serif" font-size="48" fill="url(#tile)">)svg";
  for (int span = 0; span < 12; ++span) {
    body += R"svg(<tspan clip-path="url(#clip)">S</tspan>)svg";
  }
  body += "</text>";
  SVGDocument document = makeDocument(body, Vector2i(200, 200));
  ON_CALL(renderer, beginPatternTile(_, _)).WillByDefault(::testing::Return(true));

  driver.draw(document);

  EXPECT_EQ(driver.textPreparationStatsForTesting().fullElementStylePasses, 1u);
  EXPECT_EQ(driver.textPreparationStatsForTesting().spanStyleVisits, 13u);
}

TEST_F(RendererDriverTest, FilterSpaceCaptureRequiresDeviceIndependentSource) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  struct Scene {
    std::string_view child;
    bool eligible;
  };
  const std::array scenes{
      Scene{R"svg(<rect x="10" y="10" width="24" height="24" fill="blue"/>)svg", true},
      Scene{R"svg(<rect x="10" y="10" width="24" height="24" stroke-width="2" stroke="blue"
                       vector-effect="non-scaling-stroke"/>)svg",
            false},
      Scene{R"svg(<rect x="10" y="10" width="24" height="24" fill="blue" opacity="0.5"/>)svg",
            false},
  };
  for (const auto& scene : scenes) {
    SCOPED_TRACE(scene.child);
    SVGDocument document = makeDocument(std::string(R"svg(
          <filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="100" height="100">
            <feGaussianBlur stdDeviation="2"/>
          </filter>
          <g transform="skewX(30)" filter="url(#f)">)svg") +
                                        std::string(scene.child) + "</g>");
    EXPECT_CALL(
        renderer,
        pushFilterLayer(
            testing::Field(&components::FilterGraph::canCaptureSourceInFilterSpace, scene.eligible),
            _));
    driver.draw(document);
    ASSERT_TRUE(testing::Mock::VerifyAndClearExpectations(&renderer));
  }
}

TEST_F(RendererDriverTest, NestedFilterOnlyBlocksTheEnclosingFilterSpaceCapture) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="100" height="100">
      <feGaussianBlur stdDeviation="2"/>
    </filter>
    <g transform="skewX(30)" filter="url(#f)">
      <rect x="10" y="10" width="24" height="24" filter="url(#f)"/>
    </g>
    <rect x="40" y="10" width="24" height="24" transform="skewX(30)" filter="url(#f)"/>
  )svg");
  constexpr auto kEligible = &components::FilterGraph::canCaptureSourceInFilterSpace;
  const testing::InSequence order;
  EXPECT_CALL(renderer, pushFilterLayer(testing::Field(kEligible, false), _));
  EXPECT_CALL(renderer, pushFilterLayer(testing::Field(kEligible, true), _)).Times(2);
  driver.draw(document);
}

TEST_F(RendererDriverTest, DrawEntityRangePreservesReferencedFilterStages) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <rect x="10" y="20" width="40" height="10" fill="red" />
  )svg",
                                      Vector2i(200, 100));

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  ASSERT_FALSE(warnings.hasWarnings());

  Entity rectEntity = entt::null;
  for (auto view = document.registry().view<components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (instance.dataHandle(document.registry()).all_of<components::ComputedPathComponent>()) {
      rectEntity = entity;
      break;
    }
  }
  ASSERT_TRUE(rectEntity != entt::null);

  Entity filterEntity = document.registry().create();
  document.registry().emplace<components::IdComponent>(filterEntity, RcString("refFilter"));
  components::ComputedFilterComponent computedFilter;
  computedFilter.filterGraph.colorInterpolationFilters = ColorInterpolationFilters::LinearRGB;
  components::FilterNode referencedNode;
  referencedNode.primitive = components::filter_primitive::GaussianBlur{
      .stdDeviationX = 6.0,
      .stdDeviationY = 7.0,
  };
  referencedNode.inputs.push_back(components::FilterInput{});
  computedFilter.filterGraph.nodes.push_back(std::move(referencedNode));
  document.registry().emplace<components::ComputedFilterComponent>(filterEntity,
                                                                   std::move(computedFilter));

  auto& instance = document.registry().get<components::RenderingInstanceComponent>(rectEntity);
  instance.resolvedFilter = std::vector<FilterEffect>{
      FilterEffect(FilterEffect::ElementReference(Reference("#refFilter"))),
      FilterEffect(FilterEffect::HueRotate{45.0}),
  };

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillOnce([](const components::FilterGraph& graph, const std::optional<Box2d>& region) {
        EXPECT_FALSE(region.has_value());
        EXPECT_EQ(graph.colorInterpolationFilters, ColorInterpolationFilters::SRGB);
        ASSERT_EQ(graph.nodes.size(), 1u);
        const auto* hue =
            std::get_if<components::filter_primitive::ColorMatrix>(&graph.nodes[0].primitive);
        ASSERT_NE(hue, nullptr);
        EXPECT_THAT(hue->values, testing::ElementsAre(45.0));
      })
      .WillOnce([](const components::FilterGraph& graph, const std::optional<Box2d>& region) {
        ASSERT_TRUE(region.has_value());
        EXPECT_NEAR(region->topLeft.x, 6.0, 1e-6);
        EXPECT_NEAR(region->topLeft.y, 19.0, 1e-6);
        EXPECT_NEAR(region->width(), 48.0, 1e-6);
        EXPECT_NEAR(region->height(), 12.0, 1e-6);
        EXPECT_EQ(graph.colorInterpolationFilters, ColorInterpolationFilters::LinearRGB);
        ASSERT_EQ(graph.nodes.size(), 1u);
        const auto* blur =
            std::get_if<components::filter_primitive::GaussianBlur>(&graph.nodes[0].primitive);
        ASSERT_NE(blur, nullptr);
        EXPECT_DOUBLE_EQ(blur->stdDeviationX, 6.0);
        EXPECT_DOUBLE_EQ(blur->stdDeviationY, 7.0);
      });
  EXPECT_CALL(renderer, popFilterLayer()).Times(2);

  RenderViewport viewport;
  viewport.size = Vector2d(200, 100);
  viewport.devicePixelRatio = 1.0;

  driver.drawEntityRange(document.registry(), rectEntity, rectEntity, viewport, Transform2d());
}

TEST_F(RendererDriverTest, ResolvesSpanFallbackPaintFromAncestorStyle) {
  SVGDocument document = makeDocument(R"svg(
    <text x="10" y="20"
          fill="url(#missing-fill) rgb(200,10,20)"
          stroke="url(#missing-stroke) rgb(10,120,30)">
      <tspan>Text</tspan>
    </text>
  )svg",
                                      Vector2i(120, 40));

  const css::RGBA fallbackFill(200, 10, 20, 255);
  const css::RGBA fallbackStroke(10, 120, 30, 255);

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
        const auto spanIt =
            std::find_if(text.spans.begin(), text.spans.end(), [](const auto& span) {
              return std::string_view(span.text).substr(span.start, span.end - span.start) ==
                     "Text";
            });
        ASSERT_NE(spanIt, text.spans.end());
        const auto* fill = std::get_if<PaintServer::Solid>(&spanIt->resolvedFill);
        const auto* stroke = std::get_if<PaintServer::Solid>(&spanIt->resolvedStroke);
        ASSERT_NE(fill, nullptr);
        ASSERT_NE(stroke, nullptr);
        EXPECT_EQ(fill->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f), fallbackFill);
        EXPECT_EQ(stroke->color.resolve(css::RGBA(0, 0, 0, 255), 1.0f), fallbackStroke);
      });

  driver.draw(document);
}

/// A sink holding one warning at a location with @p line.
ParseWarningSink WarningOnLine(std::size_t line) {
  ParseWarningSink sink;
  sink.add(ParseDiagnostic::Warning(
      "Repeated warning",
      FileOffset::OffsetWithLineInfo(4, FileOffset::LineInfo{.line = line, .offsetOnLine = 4})));
  return sink;
}

// Two preparations whose warnings differ only in line information found different warnings, so a
// later collecting sink receives both.
TEST(SubDocumentWarningsTest, BatchesDifferingOnlyInLineInfoAreBothHeld) {
  SVGDocument subDocument;
  const ParseWarningSink first = WarningOnLine(1);
  const ParseWarningSink second = WarningOnLine(2);
  details::HoldSubDocumentWarnings(subDocument.registry(), first);
  details::HoldSubDocumentWarnings(subDocument.registry(), second);
  ParseWarningSink host;
  details::DeliverHeldSubDocumentWarnings(subDocument.registry(), host);
  EXPECT_THAT(host.warnings(),
              testing::ElementsAre(first.warnings().front(), second.warnings().front()));
}

TEST_F(RendererDriverTest, ComputeEntityRangeBoundsDistinguishesEmptyFromUnmodeledContent) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  std::string overLimitPrimitives;
  for (std::size_t i = 0; i < components::kMaximumFilterGraphNodes + 1; ++i) {
    overLimitPrimitives += "<feOffset/>";
  }
  auto document = makeDocument(
      R"svg(
    <defs>
      <marker id="m" markerWidth="4" markerHeight="4"><rect width="4" height="4" fill="red"/></marker>
      <filter id="droppedFilter"><feOffset/></filter>
      <filter id="overLimitFilter">)svg" +
          overLimitPrimitives + R"svg(</filter>
    </defs>
    <rect id="hidden" x="2" y="2" width="10" height="10" fill="red" display="none"/>
    <use id="missingUse" href="#doesNotExist"/>
    <rect id="zeroWidth" x="2" y="2" width="0" height="20" fill="blue"/>
    <g id="failedFilter" filter="url(#droppedFilter)">
      <rect x="2" y="2" width="10" height="10" fill="purple"/>
    </g>
    <g id="overLimitElement" filter="url(#overLimitFilter)">
      <rect x="2" y="2" width="10" height="10" fill="orange"/>
    </g>
    <rect id="missingFilter" x="2" y="2" width="10" height="10" fill="green"
          filter="url(#doesNotExist)"/>
    <path id="marked" d="M4 4 L20 20" stroke="black" marker-end="url(#m)"/>
    <text id="label" x="4" y="20">hi</text>
  )svg",
      Vector2i(64, 64));
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, false, warnings);
  const auto droppedFilter = document.querySelector("#droppedFilter");
  ASSERT_THAT(droppedFilter, testing::Ne(std::nullopt));
  droppedFilter->entityHandle().remove<components::ComputedFilterComponent>();
  const RenderViewport viewport{.size = Vector2d(64, 64)};

  const auto checkBounds = [&](std::string_view selector, bool expectedUnknown) {
    SCOPED_TRACE(selector);
    const auto element = document.querySelector(selector);
    ASSERT_THAT(element, testing::Ne(std::nullopt));
    const Entity entity = element->entityHandle().entity();
    bool unknown = !expectedUnknown;
    const auto bounds = driver.computeEntityRangeBounds(
        document.registry(), entity, entity, viewport, Transform2d(),
        RendererDriver::EntityRangeBoundsOptions{.clipToCanvas = false, .outUnknown = &unknown});
    EXPECT_THAT(bounds, testing::Eq(std::nullopt));
    EXPECT_THAT(unknown, testing::Eq(expectedUnknown));
  };

  checkBounds("#hidden", /*expectedUnknown=*/false);
  checkBounds("#missingUse", /*expectedUnknown=*/false);
  checkBounds("#zeroWidth", /*expectedUnknown=*/false);
  checkBounds("#failedFilter", /*expectedUnknown=*/false);
  checkBounds("#overLimitElement", /*expectedUnknown=*/true);
  checkBounds("#missingFilter", /*expectedUnknown=*/true);
  checkBounds("#marked", /*expectedUnknown=*/true);
  checkBounds("#label", /*expectedUnknown=*/true);
}

TEST_F(RendererDriverTest, FilterPrimitiveLimitRendersUnfilteredAndWarns) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  const auto repeat = [](std::string_view item, std::size_t count) {
    std::string result;
    for (std::size_t i = 0; i < count; ++i) {
      result += item;
    }
    return result;
  };
  const auto repeatCss = [](std::string_view item, std::size_t count) {
    std::string result;
    for (std::size_t i = 0; i < count; ++i) {
      if (i != 0) {
        result += ' ';
      }
      result += item;
    }
    return result;
  };
  const auto warningReason = [](std::string_view reason) {
    return Field(&ParseDiagnostic::reason, Eq(RcString(reason)));
  };
  const auto checkCase = [&](std::string_view name, std::string_view body, int expectedFilterLayers,
                             int expectedDraws,
                             testing::Matcher<const std::vector<ParseDiagnostic>&> matcher) {
    SCOPED_TRACE(name);
    SVGDocument document = makeDocument(body, Vector2i(32, 32));
    ParseWarningSink warnings;
    ::testing::NiceMock<MockRendererInterface> caseRenderer;
    RendererDriver caseDriver(caseRenderer, /*verbose=*/false, /*securityStats=*/nullptr,
                              /*externalUseStyleWork=*/nullptr, &warnings);

    EXPECT_CALL(caseRenderer, beginFrame(_)).Times(1);
    EXPECT_CALL(caseRenderer, endFrame()).Times(1);
    EXPECT_CALL(caseRenderer, pushFilterLayer(_, _)).Times(expectedFilterLayers);
    EXPECT_CALL(caseRenderer, popFilterLayer()).Times(expectedFilterLayers);
    EXPECT_CALL(caseRenderer, drawPath(_, _)).Times(expectedDraws);

    caseDriver.draw(document);
    EXPECT_THAT(warnings.warnings(), matcher);
  };

  checkCase("css_at_limit",
            R"svg(<rect x="4" y="4" width="8" height="8" fill="seagreen" filter=")svg" +
                repeatCss("opacity(1)", 32) + R"svg("/>)svg",
            /*expectedFilterLayers=*/1, /*expectedDraws=*/1, testing::IsEmpty());
  checkCase("css_over_limit_33",
            R"svg(<rect x="4" y="4" width="8" height="8" fill="seagreen" filter=")svg" +
                repeatCss("opacity(1)", 33) + R"svg("/>)svg",
            /*expectedFilterLayers=*/0, /*expectedDraws=*/1,
            testing::ElementsAre(warningReason("Filter primitive limit exceeded")));
  checkCase("css_over_limit_1024",
            R"svg(<rect x="4" y="4" width="8" height="8" fill="seagreen" filter=")svg" +
                repeatCss("opacity(1)", 1024) + R"svg("/>)svg",
            /*expectedFilterLayers=*/0, /*expectedDraws=*/1,
            testing::ElementsAre(warningReason("Filter primitive limit exceeded")));
  checkCase("url_chain_over_limit",
            "<defs><filter id=\"a\">" + repeat("<feOffset/>", 16) + "</filter><filter id=\"b\">" +
                repeat("<feOffset/>", 17) +
                R"svg(</filter></defs><rect x="4" y="4" width="8" height="8" fill="seagreen"
                      filter="url(#a) url(#b)"/>)svg",
            /*expectedFilterLayers=*/0, /*expectedDraws=*/1,
            testing::ElementsAre(warningReason("Filter primitive limit exceeded")));
  checkCase(
      "svg_filter_over_limit_no_duplicate_warning",
      "<defs><filter id=\"over\">" + repeat("<feOffset/>", 33) +
          R"svg(</filter></defs><rect x="4" y="4" width="8" height="8" fill="seagreen"
                      filter="url(#over)"/>)svg",
      /*expectedFilterLayers=*/0, /*expectedDraws=*/1,
      testing::ElementsAre(warningReason("Filter primitive limit exceeded in filter \"over\"")));
  checkCase(
      "mixed_chain_with_over_limit_svg_filter",
      "<defs><filter id=\"over\">" + repeat("<feOffset/>", 33) +
          "</filter><filter id=\"ok\"><feOffset/></filter></defs>"
          R"svg(<rect x="4" y="4" width="8" height="8" fill="seagreen"
                      filter="url(#over) url(#ok)"/>)svg",
      /*expectedFilterLayers=*/0, /*expectedDraws=*/1,
      testing::ElementsAre(warningReason("Filter primitive limit exceeded in filter \"over\"")));
  checkCase("per_primitive_merge_limit_still_hides",
            "<defs><filter id=\"overMerge\"><feMerge>" + repeat("<feMergeNode/>", 17) +
                R"svg(</feMerge></filter></defs>
                <rect x="4" y="4" width="8" height="8" fill="seagreen"
                      filter="url(#overMerge)"/>)svg",
            /*expectedFilterLayers=*/0, /*expectedDraws=*/0,
            testing::ElementsAre(
                warningReason("Filter merge input limit exceeded in filter \"overMerge\"")));
}

TEST_F(RendererDriverTest, DrawInterruptiblyAbortsMidPrepareBeforeDrawing) {
  std::string body = "<style>.active + rect { fill: green; }</style>";
  for (int i = 0; i < 16; ++i) {
    body += "<rect id=\"r" + std::to_string(i) + "\" x=\"" + std::to_string(i * 4) +
            "\" y=\"0\" width=\"3\" height=\"10\" fill=\"red\"/>";
  }
  const RenderViewport viewport{.size = Vector2d(64, 16)};
  const auto collectEntityIds = [](auto view) {
    std::vector<std::uint32_t> ids;
    for (const Entity entity : view) {
      ids.push_back(static_cast<std::uint32_t>(entt::to_integral(entity)));
    }
    return ids;
  };

  // Case 1: Cancel inside createComputedComponents right after ComputeFrameStyles has populated
  // ComputedStyleComponent, before subsystem instantiation or tree traversal finishes.
  {
    SVGDocument document = makeDocument(body, Vector2i(64, 16));
    const std::size_t initialStyleCount =
        document.registry().view<components::ComputedStyleComponent>().size();
    bool sawComputedStyles = false;
    auto cancelAfterStylePass = [&]() {
      if (document.registry().view<components::ComputedStyleComponent>().size() >
          initialStyleCount) {
        sawComputedStyles = true;
        return true;
      }
      return false;
    };

    EXPECT_CALL(renderer, beginFrame(_)).Times(0);
    EXPECT_CALL(renderer, drawPath(_, _)).Times(0);

    RendererDriver::InterruptibleDrawTimings cancelledTimings;
    EXPECT_FALSE(driver.drawInterruptibly(document, viewport, Transform2d(), cancelAfterStylePass,
                                          &cancelledTimings));
    EXPECT_TRUE(sawComputedStyles);
    EXPECT_THAT(collectEntityIds(document.registry().view<components::ComputedStyleComponent>()),
                testing::IsEmpty())
        << "Mid-prepare cancellation must discard partially computed styles";
    EXPECT_GE(cancelledTimings.prepareMs, 0.0);
    EXPECT_DOUBLE_EQ(cancelledTimings.drawMs, 0.0);

    // Mutate an attribute on the never-built document and verify the follow-up uncancelled render
    // recomputes styles and draws the updated color rather than reusing stale pre-cancel styles.
    auto rect0 = document.querySelector("#r0");
    ASSERT_THAT(rect0, testing::Ne(std::nullopt));
    rect0->setAttribute("fill", "blue");

    ::testing::Mock::VerifyAndClearExpectations(&renderer);
    EXPECT_CALL(renderer, beginFrame(_)).Times(1);
    EXPECT_CALL(renderer, drawPath(_, _)).Times(16);

    RendererDriver::InterruptibleDrawTimings completedTimings;
    EXPECT_TRUE(driver.drawInterruptibly(
        document, viewport, Transform2d(), []() { return false; }, &completedTimings));
    EXPECT_GE(completedTimings.prepareMs, 0.0);
    EXPECT_GE(completedTimings.drawMs, 0.0);

    const auto* computedStyle = document.registry().try_get<components::ComputedStyleComponent>(
        rect0->entityHandle().entity());
    ASSERT_NE(computedStyle, nullptr);
    EXPECT_EQ(computedStyle->properties()->fill.get().value(),
              PaintServer::Solid(css::Color(css::RGBA(0, 0, 255, 255))));
  }

  // Case 2: Cancel inside RenderingContextImpl::traverseTree after some RenderingInstanceComponents
  // have already been emplaced, before traversal completes or drawing begins.
  {
    SVGDocument document = makeDocument(body, Vector2i(64, 16));
    bool sawPartialInstances = false;
    auto cancelMidTraversal = [&]() {
      if (document.registry().view<components::RenderingInstanceComponent>().size() >= 4u) {
        sawPartialInstances = true;
        return true;
      }
      return false;
    };

    ::testing::Mock::VerifyAndClearExpectations(&renderer);
    EXPECT_CALL(renderer, beginFrame(_)).Times(0);
    EXPECT_CALL(renderer, drawPath(_, _)).Times(0);

    RendererDriver::InterruptibleDrawTimings cancelledTimings;
    EXPECT_FALSE(driver.drawInterruptibly(document, viewport, Transform2d(), cancelMidTraversal,
                                          &cancelledTimings));
    EXPECT_TRUE(sawPartialInstances);
    EXPECT_THAT(
        collectEntityIds(document.registry().view<components::RenderingInstanceComponent>()),
        testing::IsEmpty())
        << "Mid-traversal cancellation must invalidate partial render instances";
    EXPECT_THAT(collectEntityIds(document.registry().view<components::ComputedStyleComponent>()),
                testing::IsEmpty())
        << "Mid-traversal cancellation must discard computed styles on a never-built document";
    EXPECT_GE(cancelledTimings.prepareMs, 0.0);
    EXPECT_DOUBLE_EQ(cancelledTimings.drawMs, 0.0);

    // Trigger a sibling-selector match (.active + rect) between traversal cancellation and retry
    // so stale ComputedStyleComponent on #r1 would be exposed.
    auto rect0 = document.querySelector("#r0");
    auto rect1 = document.querySelector("#r1");
    ASSERT_THAT(rect0, testing::Ne(std::nullopt));
    ASSERT_THAT(rect1, testing::Ne(std::nullopt));
    rect0->setAttribute("class", "active");

    ::testing::Mock::VerifyAndClearExpectations(&renderer);
    EXPECT_CALL(renderer, beginFrame(_)).Times(1);
    EXPECT_CALL(renderer, drawPath(_, _)).Times(16);

    RendererDriver::InterruptibleDrawTimings completedTimings;
    EXPECT_TRUE(driver.drawInterruptibly(
        document, viewport, Transform2d(), []() { return false; }, &completedTimings));
    EXPECT_GE(completedTimings.prepareMs, 0.0);
    EXPECT_GE(completedTimings.drawMs, 0.0);

    const auto* siblingStyle = document.registry().try_get<components::ComputedStyleComponent>(
        rect1->entityHandle().entity());
    ASSERT_NE(siblingStyle, nullptr);
    EXPECT_EQ(siblingStyle->properties()->fill.get().value(),
              PaintServer::Solid(css::Color(css::RGBA(0, 128, 0, 255))));
  }
}

/// A comma-separated list of \p count color stops that alternate between white and black.
std::string AlternatingGradientStops(int count) {
  std::string stops;
  for (int i = 0; i < count; ++i) {
    stops += (i > 0) ? ", " : "";
    stops += (i % 2 == 0) ? "white" : "black";
  }
  return stops;
}

TEST_F(RendererDriverTest, CssGradientMaskDrawsAGradientInsteadOfAnImage) {
  SVGDocument document = makeDocument(
      R"svg(<rect width="16" height="16" fill="green"
                  style="mask-image: linear-gradient(to right, white, transparent)"/>)svg",
      Vector2i(16, 16));

  EXPECT_CALL(renderer, drawImage(_, _)).Times(0);
  EXPECT_CALL(renderer, pushMaskCompositeLayer(_)).Times(0);
  EXPECT_CALL(renderer, setPaint(_)).Times(testing::AnyNumber());
  EXPECT_CALL(renderer, setPaint(testing::Field(
                            "fill", &PaintParams::fill,
                            testing::VariantWith<components::PaintResolvedReference>(testing::_))))
      .WillOnce([](const PaintParams& paint) {
        const EntityHandle server =
            std::get<components::PaintResolvedReference>(paint.fill).reference.handle;
        const auto* gradient = server.try_get<components::ComputedGradientComponent>();
        ASSERT_NE(gradient, nullptr);
        EXPECT_TRUE(gradient->initialized);
        EXPECT_THAT(gradient->stops, testing::SizeIs(2));
        EXPECT_TRUE(server.all_of<components::ComputedLinearGradientComponent>());
      });

  driver.draw(document);
}

TEST_F(RendererDriverTest, CssMaskGradientStopLimitFailsClosed) {
  // Each layer costs its 256 stops and a constant for its draws, so the frame limit allows about
  // 480 layers of the 640 here. One CSS rule holds at most 16384 component values, which leaves
  // room for 21 such layers, so the elements and not the layers have to add up to the limit.
  constexpr int kLayers = 16;
  constexpr int kElements = 40;
  std::string layers;
  for (int i = 0; i < kLayers; ++i) {
    layers += (i > 0) ? ", " : "";
    layers += "linear-gradient(" + AlternatingGradientStops(256) + ")";
  }
  std::string body = "<style>rect { mask-image: " + layers + "; }</style>";
  for (int i = 0; i < kElements; ++i) {
    body += R"svg(<rect width="16" height="16" fill="green"/>)svg";
  }
  SVGDocument document = makeDocument(body, Vector2i(16, 16));

  RendererCssMaskWorkBudget budget;
  ON_CALL(renderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));
  int maskPushes = 0;
  ON_CALL(renderer, pushMask(_, _)).WillByDefault([&](const std::optional<Box2d>&, MaskType) {
    ++maskPushes;
  });
  int pathDraws = 0;
  ON_CALL(renderer, drawPath(_, _)).WillByDefault([&](const PathShape&, const StrokeParams&) {
    ++pathDraws;
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(renderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.gradientStopsExhausted);
  // Elements over the limit are hidden without opening a mask.
  EXPECT_GT(maskPushes, 0);
  EXPECT_LT(maskPushes, kElements);
  EXPECT_LE(maskPushes * kLayers * 256,
            static_cast<int>(RendererCssMaskWorkBudget::kMaxGradientStopsPerFrame));
  EXPECT_EQ(pathDraws, maskPushes);
}

TEST_F(RendererDriverTest, ValidMasksOverTheLayerOrStopLimitHideTheElement) {
  std::string layers;
  for (std::size_t i = 0; i <= kMaxMaskLayers; ++i) {
    layers += (i > 0) ? ", " : "";
    layers += "linear-gradient(white, white)";
  }
  const std::string stops = AlternatingGradientStops(static_cast<int>(kMaxCssGradientStops) + 1);

  struct Case {
    std::string name;
    std::string mask;
    int expectedDraws;
  };
  // An invalid value leaves the element without a mask, as CSS requires.
  for (const Case& testCase :
       {Case{"too many layers", "mask-image: " + layers, 0},
        Case{"too many layers in the shorthand", "mask: " + layers, 0},
        Case{"too many linear stops", "mask-image: linear-gradient(" + stops + ")", 0},
        Case{"too many radial stops", "mask-image: radial-gradient(" + stops + ")", 0},
        Case{"too many layers, one invalid", "mask-image: " + layers + ", 5px", 1}}) {
    SCOPED_TRACE(testCase.name);
    SVGDocument document = makeDocument(
        "<rect width=\"16\" height=\"16\" fill=\"green\" style=\"" + testCase.mask + "\"/>",
        Vector2i(16, 16));
    ::testing::NiceMock<MockRendererInterface> mockRenderer;
    EXPECT_CALL(mockRenderer, drawPath(_, _)).Times(testCase.expectedDraws);
    RendererDriver caseDriver(mockRenderer);
    caseDriver.draw(document);
  }
}

TEST_F(RendererDriverTest, CssMaskLayersPollCancellationBetweenLayers) {
  std::string layers;
  for (int i = 0; i < 8; ++i) {
    layers += (i > 0) ? ", " : "";
    layers += "linear-gradient(to right, white, transparent)";
  }
  SVGDocument document =
      makeDocument(R"svg(<rect width="16" height="16" fill="green" style="mask-image: )svg" +
                       layers + R"svg("/>)svg",
                   Vector2i(16, 16));

  int layerDraws = 0;
  ON_CALL(renderer, drawRect(_, _)).WillByDefault([&](const Box2d&, const StrokeParams&) {
    ++layerDraws;
  });
  // The incomplete stack is cleared, so that it cannot reveal the element.
  EXPECT_CALL(renderer, pushMaskCompositeLayer(MaskComposite::Intersect)).Times(1);

  const bool completed =
      driver.drawInterruptibly(document, RenderViewport{.size = Vector2d(16, 16)}, Transform2d(),
                               [&layerDraws]() { return layerDraws >= 2; });
  EXPECT_FALSE(completed);
  EXPECT_EQ(layerDraws, 2);
}

TEST_F(RendererDriverTest, CssMaskWorkBudgetIsSharedAcrossIndependentTileDrivers) {
  const std::string body =
      R"svg(<rect width="16" height="16" fill="green" style="mask-image: linear-gradient()svg" +
      AlternatingGradientStops(40) + R"svg()"/>)svg";
  SVGDocument doc1 = makeDocument(body, Vector2i(16, 16));
  SVGDocument doc2 = makeDocument(body, Vector2i(16, 16));

  RendererCssMaskWorkBudget sharedBudget;
  sharedBudget.remainingGradientStops = 79;  // Enough for one of the two gradients.
  ::testing::NiceMock<tests::MockRendererInterface> tile1;
  ::testing::NiceMock<tests::MockRendererInterface> tile2;
  ON_CALL(tile1, cssMaskWorkBudget()).WillByDefault(::testing::Return(&sharedBudget));
  ON_CALL(tile2, cssMaskWorkBudget()).WillByDefault(::testing::Return(&sharedBudget));
  EXPECT_CALL(tile1, pushMask(_, _)).Times(1);
  EXPECT_CALL(tile2, pushMask(_, _)).Times(0);

  RendererDriver::SecurityStats stats1;
  RendererDriver driver1(tile1, /*verbose=*/false, &stats1);
  driver1.draw(doc1);
  EXPECT_FALSE(stats1.cssMaskWorkRejected);
  EXPECT_FALSE(sharedBudget.gradientStopsExhausted);

  RendererDriver::SecurityStats stats2;
  RendererDriver driver2(tile2, /*verbose=*/false, &stats2);
  driver2.draw(doc2);
  EXPECT_TRUE(stats2.cssMaskWorkRejected);
  EXPECT_TRUE(sharedBudget.gradientStopsExhausted);
}

TEST_F(RendererDriverTest, SharedStylesheetMaskGradientsShareImmutablePayloadsAcrossInstances) {
  std::string stops;
  for (int i = 0; i < 64; ++i) {
    if (i > 0) {
      stops += ", ";
    }
    stops += (i % 2 == 0) ? "white" : "black";
  }
  std::string layers;
  for (int i = 0; i < 16; ++i) {
    if (i > 0) {
      layers += ", ";
    }
    layers += "linear-gradient(" + stops + ")";
  }
  std::string body = "<style>rect { mask-image: " + layers + "; }</style>";
  for (int i = 0; i < 128; ++i) {
    body += R"svg(<rect width="8" height="8" fill="green"/>)svg";
  }
  SVGDocument document = makeDocument(body, Vector2i(8, 8));

  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  const void* sharedOwner = nullptr;
  const void* sharedLayerVec = nullptr;
  const CssLinearGradient* sharedLayer0 = nullptr;
  int maskedRects = 0;
  for (auto view = document.registry().view<components::RenderingInstanceComponent>();
       auto entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (!instance.mask.has_value() || instance.mask->layers().empty()) {
      continue;
    }
    ASSERT_NE(instance.mask->computedStyleOwner, nullptr);
    ASSERT_NE(instance.mask->sharedLayers, nullptr);
    const auto* lin = std::get_if<const CssLinearGradient*>(&instance.mask->layers()[0].cssImage);
    ASSERT_NE(lin, nullptr);
    ASSERT_NE(*lin, nullptr);
    if (sharedOwner == nullptr) {
      sharedOwner = instance.mask->computedStyleOwner.get();
      sharedLayerVec = instance.mask->sharedLayers.get();
      sharedLayer0 = *lin;
    } else {
      EXPECT_EQ(instance.mask->computedStyleOwner.get(), sharedOwner);
      EXPECT_EQ(instance.mask->sharedLayers.get(), sharedLayerVec);
      EXPECT_EQ(*lin, sharedLayer0);
    }
    ++maskedRects;
  }
  EXPECT_EQ(maskedRects, 128);
  const auto* layerBudget =
      document.registry().ctx().find<components::ResolvedMaskLayerResourceBudget>();
  ASSERT_NE(layerBudget, nullptr);
  EXPECT_FALSE(layerBudget->rejected());
  EXPECT_EQ(layerBudget->allocatedLayers(), 16u);
}

TEST_F(RendererDriverTest, MaskLayerBudgetDoesNotAccumulateOverRetainedUpdates) {
  SVGDocument document = makeDocument(R"svg(
    <rect id="masked" width="8" height="8" fill="green"
          style="mask-image: linear-gradient(white, transparent),
                             linear-gradient(to right, white, transparent)"/>
    <rect id="edited" width="4" height="4" fill="blue"/>
  )svg",
                                      Vector2i(8, 8));
  Registry& registry = document.registry();
  registry.ctx().emplace<components::ResolvedMaskLayerResourceBudget>().setLimitForTesting(2u);

  ParseWarningSink warnings;
  components::RenderingContext context(registry);
  context.instantiateRenderTree(false, warnings);
  const auto& counters = registry.ctx().get<components::RenderTreeState>().counters;
  const auto retainedUpdates = counters.retainedUpdates;

  for (const char* opacity : {"0.5", "0.25", "0.75"}) {
    SCOPED_TRACE(testing::Message() << "opacity=" << opacity);
    document.querySelector("#edited")->setAttribute("opacity", opacity);
    context.instantiateRenderTree(false, warnings);

    const auto* instance = document.querySelector("#masked")
                               ->entityHandle()
                               .try_get<components::RenderingInstanceComponent>();
    ASSERT_NE(instance, nullptr);
    ASSERT_TRUE(instance->mask.has_value());
    EXPECT_EQ(instance->mask->layers().size(), 2u);
    EXPECT_FALSE(registry.ctx().get<components::ResolvedMaskLayerResourceBudget>().rejected());
  }
  EXPECT_GT(counters.retainedUpdates, retainedUpdates);
}

TEST_F(RendererDriverTest, UniqueInlineMaskLayersExceedingBudgetFailClosed) {
  std::string body;
  for (int i = 0; i < 8; ++i) {
    std::string layers;
    for (int l = 0; l < 8; ++l) {
      if (l > 0) {
        layers += ", ";
      }
      layers += "linear-gradient(" + std::to_string(i * 8 + l) + "deg, white, transparent)";
    }
    body += R"svg(<rect width="8" height="8" fill="green" style="mask-image: )svg" + layers +
            R"svg("/>)svg";
  }
  SVGDocument document = makeDocument(body, Vector2i(8, 8));
  auto& layerBudget =
      document.registry().ctx().emplace<components::ResolvedMaskLayerResourceBudget>();
  layerBudget.setLimitForTesting(32u);

  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  EXPECT_TRUE(layerBudget.rejected());
  EXPECT_EQ(layerBudget.allocatedLayers(), 32u);

  int admittedRects = 0;
  int failClosedRects = 0;
  for (auto view = document.registry().view<components::RenderingInstanceComponent>();
       auto entity : view) {
    const auto& instance = view.get<components::RenderingInstanceComponent>(entity);
    if (!instance.mask.has_value()) {
      continue;
    }
    const auto layers = instance.mask->layers();
    if (layers.size() == 8u) {
      ++admittedRects;
    } else {
      ASSERT_EQ(layers.size(), 1u);
      EXPECT_TRUE(layers[0].isNone);
      EXPECT_EQ(instance.mask->sharedLayers, components::ResolvedMask::RejectedEmptyMaskLayers());
      ++failClosedRects;
    }
  }
  EXPECT_EQ(admittedRects, 4);
  EXPECT_EQ(failClosedRects, 4);
}

TEST_F(RendererDriverTest, MultiMaskUrlFanoutStopsImmediatelyAfterShadowBudgetRejection) {
  // Build a 6-level <use> fan-out (~127 entities per mask) so InstantiateMainShadowTrees stays
  // well within budget while PopulateOffscreenPaintTrees crosses the 16,384-entity limit midway
  // through extraMaskBranches() and short-circuits immediately.
  std::string body = "<defs>";
  for (int level = 0; level < 6; ++level) {
    body += "<g id=\"dag" + std::to_string(level) + "\"><use href=\"#dag" +
            std::to_string(level + 1) + "\"/><use href=\"#dag" + std::to_string(level + 1) +
            "\"/></g>";
  }
  body += R"svg(<rect id="dag6" width="4" height="4" fill="white"/>)svg";
  std::string maskList;
  for (int i = 0; i < 64; ++i) {
    body += "<mask id=\"m" + std::to_string(i) + "\"><use href=\"#dag0\"/></mask>";
    if (i > 0) {
      maskList += ", ";
    }
    maskList += "url(#m" + std::to_string(i) + ")";
  }
  body += "</defs><style>rect.target { mask-image: " + maskList + "; }</style>";
  for (int i = 0; i < 64; ++i) {
    body += R"svg(<rect class="target" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  const auto* budget = document.registry().ctx().find<components::ShadowTreeResourceBudget>();
  ASSERT_NE(budget, nullptr);
  EXPECT_TRUE(budget->rejected());
  EXPECT_GT(budget->generatedEntities(), 0u);
  EXPECT_LE(budget->generatedEntities(),
            components::ShadowTreeResourceBudget::kMaximumGeneratedEntities);
  // Only the first rejection adds a warning, not each remaining mask URL and host.
  EXPECT_LE(warnings.warnings().size(), 2u);
}

TEST_F(RendererDriverTest, SharedMultiUrlMaskRuleSharesExtraOffscreenMaskBranches) {
  std::string body = "<defs>";
  std::string maskList;
  for (int i = 0; i < 64; ++i) {
    body += "<mask id=\"m" + std::to_string(i) +
            R"svg("><rect width="8" height="8" fill="white"/></mask>)svg";
    if (i > 0) {
      maskList += ", ";
    }
    maskList += "url(#m" + std::to_string(i) + ")";
  }
  body += "</defs><style>rect.masked { mask-image: " + maskList + "; }</style>";
  for (int i = 0; i < 128; ++i) {
    body += R"svg(<rect class="masked" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  const void* sharedExtraPtr = nullptr;
  int hostsWithExtras = 0;
  for (auto view = document.registry().view<components::OffscreenShadowTreeComponent>();
       auto entity : view) {
    const auto& offscreen = view.get<components::OffscreenShadowTreeComponent>(entity);
    if (offscreen.extraMaskBranches().empty()) {
      continue;
    }
    EXPECT_EQ(offscreen.extraMaskBranches().size(), 63u);
    ASSERT_NE(offscreen.sharedExtraMaskBranches(), nullptr);
    if (sharedExtraPtr == nullptr) {
      sharedExtraPtr = offscreen.sharedExtraMaskBranches().get();
    } else {
      EXPECT_EQ(offscreen.sharedExtraMaskBranches().get(), sharedExtraPtr);
    }
    ++hostsWithExtras;
  }
  EXPECT_EQ(hostsWithExtras, 128);
}

TEST_F(RendererDriverTest, MultiLayerMaskReplayBudgetStopsRepeatedMaskAmplification) {
  // 256 hosts x 64 repeated url(#m) layers x 63 shapes inside #m = 1,048,576 mask replays if
  // unbounded. The per-frame mask replay budget must cap replay work and fail closed cleanly.
  std::string maskShapes;
  for (int i = 0; i < 63; ++i) {
    maskShapes += R"svg(<rect width="4" height="4" fill="white"/>)svg";
  }
  std::string maskList;
  for (int i = 0; i < 64; ++i) {
    if (i > 0) {
      maskList += ", ";
    }
    maskList += "url(#m)";
  }
  std::string body = "<defs><mask id=\"m\">" + maskShapes +
                     "</mask></defs><style>rect.host { mask-image: " + maskList + "; }</style>";
  for (int i = 0; i < 64; ++i) {
    body += R"svg(<rect class="host" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  RendererCssMaskWorkBudget budget;
  ::testing::NiceMock<MockRendererInterface> mockRenderer;
  ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

  int maskCompositeLayerPushes = 0;
  ON_CALL(mockRenderer, pushMaskCompositeLayer(_)).WillByDefault([&](MaskComposite) {
    ++maskCompositeLayerPushes;
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.maskReplayExhausted);
  // 64 * 64 = 4,096 potential mask composite pushes; 64K replay budget (~64 instances/layer)
  // caps this around ~1,024 pushes instead of running all 4,096.
  EXPECT_LT(maskCompositeLayerPushes, 1200);
}

/// Elements that share mask content must not each list or search every instance of the document to
/// find it.
TEST_F(RendererDriverTest, LookupsOfSharedMaskContentGrowLinearly) {
  const auto visitedInstances = [&](std::string_view maskImage, int elements) {
    std::string body = R"svg(<defs>
        <mask id="a"><rect width="8" height="8" fill="white"/></mask>
        <mask id="b"><rect width="4" height="8" fill="white"/></mask>
      </defs>
      <rect id="host" width="8" height="8" fill="green" style="mask-image: )svg";
    body += std::string(maskImage) + "\"/>";
    for (int i = 1; i < elements; ++i) {
      body += R"svg(<use href="#host"/>)svg";
    }
    SVGDocument document = makeDocument(body, Vector2i(16, 16));
    RendererCssMaskWorkBudget budget;
    ::testing::NiceMock<MockRendererInterface> mockRenderer;
    ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));
    RendererDriver::SecurityStats stats;
    RendererDriver countingDriver(mockRenderer, /*verbose=*/false, &stats);
    countingDriver.draw(document);
    EXPECT_FALSE(stats.cssMaskWorkRejected);
    return stats.maskContentInstancesVisited;
  };

  for (const std::string_view maskImage : {"url(#a)", "url(#a), url(#b)"}) {
    SCOPED_TRACE(maskImage);
    const std::size_t few = visitedInstances(maskImage, 32);
    const std::size_t many = visitedInstances(maskImage, 128);
    EXPECT_GT(few, 0u);
    // Four times the elements have about four times the instances and four times the lookups.
    EXPECT_LE(many, 4u * few);
  }
}

TEST_F(RendererDriverTest, MultiLayerMaskReplayBudgetChargesMaskSubtreeTextWork) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // One <text> entity with 4,096 characters inside #m repeated across 64 mask layers would cost
  // only 64 entity replays without text-work accounting, yet amplify 262,144 glyphs/characters.
  std::string maskList;
  for (int i = 0; i < 64; ++i) {
    if (i > 0) {
      maskList += ", ";
    }
    maskList += "url(#m)";
  }
  const std::string textPayload(4096, 'A');
  const std::string body =
      "<defs><mask id=\"m\"><text x=\"0\" y=\"10\" fill=\"white\">" + textPayload +
      "</text></mask></defs><rect width=\"16\" height=\"16\" fill=\"green\" style=\"mask-image: " +
      maskList + "\"/>";

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  RendererCssMaskWorkBudget budget;
  ::testing::NiceMock<MockRendererInterface> mockRenderer;
  ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

  int maskCompositeLayerPushes = 0;
  ON_CALL(mockRenderer, pushMaskCompositeLayer(_)).WillByDefault([&](MaskComposite) {
    ++maskCompositeLayerPushes;
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.maskReplayExhausted);
  // 65,536 replay budget / ~4,098 units per layer caps replay around 15-16 layers instead of 64.
  EXPECT_LT(maskCompositeLayerPushes, 20);
}

TEST_F(RendererDriverTest, MultiLayerMaskReplayBudgetChargesMaskSubtreeFilterWork) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  // A single filtered child inside #m with 16 large 4,096-double convolution kernels (~512 KiB
  // per layer) repeated across 64 mask layers must charge replay work and fail closed early.
  std::string kernelValues;
  kernelValues.reserve(4096 * 2);
  for (int i = 0; i < 4096; ++i) {
    if (i > 0) {
      kernelValues += ' ';
    }
    kernelValues += (i == 0) ? '1' : '0';
  }
  std::string primitives;
  for (int i = 0; i < 16; ++i) {
    primitives += "<feConvolveMatrix order=\"64 64\" kernelMatrix=\"" + kernelValues + "\"/>";
  }
  std::string maskList;
  for (int i = 0; i < 64; ++i) {
    if (i > 0) {
      maskList += ", ";
    }
    maskList += "url(#m)";
  }
  for (const std::string_view filterAttr : {"url(#f)", "url(#f) blur(0px)"}) {
    SCOPED_TRACE(filterAttr);
    const std::string body =
        "<defs><filter id=\"f\">" + primitives +
        "</filter><mask id=\"m\"><rect width=\"8\" height=\"8\" fill=\"white\" filter=\"" +
        std::string(filterAttr) +
        "\"/></mask></defs><rect width=\"16\" height=\"16\" fill=\"green\" style=\"mask-image: " +
        maskList + "\"/>";

    SVGDocument document = makeDocument(body, Vector2i(16, 16));
    RendererCssMaskWorkBudget budget;
    ::testing::NiceMock<MockRendererInterface> mockRenderer;
    ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

    int maskCompositeLayerPushes = 0;
    ON_CALL(mockRenderer, pushMaskCompositeLayer(_)).WillByDefault([&](MaskComposite) {
      ++maskCompositeLayerPushes;
    });

    RendererDriver::SecurityStats stats;
    RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
    boundedDriver.draw(document);

    EXPECT_TRUE(stats.cssMaskWorkRejected);
    EXPECT_TRUE(budget.maskReplayExhausted);
    // 512 KiB / 256 = 2,048 units per layer; 65,536 cap stops replay around ~31 layers instead of
    // 64.
    EXPECT_LT(maskCompositeLayerPushes, 40);
  }
}

TEST_F(RendererDriverTest, MaskBranchResolutionBudgetExhaustionFailsClosed) {
  std::string body = "<defs>";
  for (int i = 0; i < 6; ++i) {
    body += "<mask id=\"m" + std::to_string(i) + "\"/>";
  }
  body += "</defs>";
  // Repeated identical hrefs in one declaration must deduplicate before charging resolutions.
  // With cap 2 across 3 distinct styles, whichever rect is visited third must fail closed rather
  // than discarding its mask.
  body += R"svg(<rect id="r0" style="mask-image: url(#m0), url(#m0), url(#m0)" )svg"
          R"svg(width="8" height="8" fill="red"/>)svg";
  body += R"svg(<rect id="r1" style="mask-image: url(#m1)" width="8" height="8" fill="red"/>)svg";
  body += R"svg(<rect id="r2" style="mask-image: url(#m2)" width="8" height="8" fill="red"/>)svg";

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  auto& branchBudget =
      document.registry().ctx().emplace<components::MaskShadowBranchResourceBudget>();
  branchBudget.setMaxMaskResolutionsForTesting(2u);

  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  EXPECT_TRUE(branchBudget.rejected());
  EXPECT_EQ(branchBudget.maskResolutions(), 2u);

  int admittedCount = 0;
  int rejectedCount = 0;
  for (const char* selector : {"#r0", "#r1", "#r2"}) {
    const auto elem = document.querySelector(selector);
    ASSERT_TRUE(elem.has_value());
    const auto* instance = elem->entityHandle().try_get<components::RenderingInstanceComponent>();
    ASSERT_NE(instance, nullptr);
    ASSERT_TRUE(instance->mask.has_value());
    EXPECT_TRUE(instance->mask->valid());
    if (instance->mask->sharedLayers == components::ResolvedMask::RejectedEmptyMaskLayers()) {
      ++rejectedCount;
    } else {
      ++admittedCount;
    }
  }
  EXPECT_EQ(admittedCount, 2);
  EXPECT_EQ(rejectedCount, 1);
}

TEST_F(RendererDriverTest, MaskExtraBranchRefsBudgetExhaustionFailsClosed) {
  std::string body = "<defs>";
  for (int i = 0; i < 4; ++i) {
    body += "<mask id=\"m" + std::to_string(i) +
            R"svg("><rect width="8" height="8" fill="white"/></mask>)svg";
  }
  body += "</defs>";
  body += R"svg(<rect id="victim" style="mask-image: url(#m0), url(#m1), url(#m2), url(#m3)" )svg"
          R"svg(width="8" height="8" fill="red"/>)svg";

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  auto& branchBudget =
      document.registry().ctx().emplace<components::MaskShadowBranchResourceBudget>();
  branchBudget.setMaxExtraBranchRefsForTesting(1u);

  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  EXPECT_TRUE(branchBudget.rejected());
  const auto victim = document.querySelector("#victim");
  ASSERT_TRUE(victim.has_value());
  const auto* instance = victim->entityHandle().try_get<components::RenderingInstanceComponent>();
  ASSERT_NE(instance, nullptr);
  ASSERT_TRUE(instance->mask.has_value());
  EXPECT_TRUE(instance->mask->valid());
  EXPECT_EQ(instance->mask->sharedLayers, components::ResolvedMask::RejectedEmptyMaskLayers());
}

TEST_F(RendererDriverTest, MultiLayerMaskInlineSvgImageSubdocumentChargesReplayBudget) {
  // Build an inline SVG <image> containing 200 child <rect> elements inside #m. The host mask
  // subtree itself has only 2 instances, so 16 hosts x 64 layers would only charge 2,048 host
  // instances unless traverseSubDocument charges the child registry's entities too.
  std::string childSvg =
      "%3Csvg%20xmlns=%22http://www.w3.org/2000/svg%22%20viewBox=%220%200%208%208%22%3E";
  for (int i = 0; i < 200; ++i) {
    childSvg += "%3Crect%20width=%224%22%20height=%224%22%20fill=%22white%22/%3E";
  }
  childSvg += "%3C/svg%3E";

  std::string maskList;
  for (int i = 0; i < 64; ++i) {
    if (i > 0) {
      maskList += ", ";
    }
    maskList += "url(#m)";
  }
  std::string body =
      "<defs><mask id=\"m\"><image width=\"8\" height=\"8\" href=\"data:image/svg+xml," + childSvg +
      "\"/></mask></defs><style>rect.host { mask-image: " + maskList + "; }</style>";
  for (int i = 0; i < 16; ++i) {
    body += R"svg(<rect class="host" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  RendererCssMaskWorkBudget budget;
  ::testing::NiceMock<MockRendererInterface> mockRenderer;
  ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

  int maskCompositeLayerPushes = 0;
  ON_CALL(mockRenderer, pushMaskCompositeLayer(_)).WillByDefault([&](MaskComposite) {
    ++maskCompositeLayerPushes;
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.maskReplayExhausted);
  // 16 * 64 = 1,024 potential layers; ~203 instances/layer hits the 64K budget around ~323 layers.
  EXPECT_LT(maskCompositeLayerPushes, 400);
}

TEST_F(RendererDriverTest, ScaleInvariantBoundsCssGradientMaskIsConservativeUnknown) {
  SVGDocument document = makeDocument(R"svg(
    <defs>
      <mask id="m"><rect width="20" height="20" fill="white"/></mask>
    </defs>
    <rect id="grad" x="10" y="10" width="20" height="20" fill="red"
          style="mask-image: linear-gradient(white, white)"/>
    <rect id="multi" x="10" y="10" width="20" height="20" fill="blue"
          style="mask-image: url(#m), linear-gradient(white, white)"/>
  )svg",
                                      Vector2i(64, 64));
  ParseWarningSink warnings;
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  for (const char* selector : {"#grad", "#multi"}) {
    const auto elem = document.querySelector(selector);
    ASSERT_TRUE(elem.has_value());
    const Entity entity = elem->entityHandle().entity();
    bool unknown = false;
    const std::optional<Box2d> bounds = RendererDriver::ComputeScaleInvariantRangeBounds(
        document.registry(), entity, entity, unknown);
    EXPECT_TRUE(unknown) << selector;
    EXPECT_FALSE(bounds.has_value()) << selector;
  }
}

TEST_F(RendererDriverTest, MultiLayerMaskCompositeBudgetStopsRepeatedNoneSubtractLayers) {
  // 64 hosts x (1 url(#m) + 63 none layers under subtract) = 4,096 potential mask composite
  // passes. Once the per-frame composite ceiling latches, all remaining layers and subsequent
  // elements must fail closed immediately without pushing more composite layers.
  std::string maskList = "url(#m)";
  for (int i = 1; i < 64; ++i) {
    maskList += ", none";
  }
  std::string body =
      R"svg(<defs><mask id="m"><rect width="4" height="4" fill="white"/></mask></defs>)svg";
  body += "<style>rect.host { mask-image: " + maskList + "; mask-composite: subtract; }</style>";
  for (int i = 0; i < 64; ++i) {
    body += R"svg(<rect class="host" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  RendererCssMaskWorkBudget budget;
  ::testing::NiceMock<MockRendererInterface> mockRenderer;
  ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

  int maskCompositeLayerPushes = 0;
  ON_CALL(mockRenderer, pushMaskCompositeLayer(_)).WillByDefault([&](MaskComposite) {
    ++maskCompositeLayerPushes;
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.maskCompositeExhausted);
  // At most kMaxMaskCompositePassesPerFrame admitted layers plus 1 fail-closed clear on the element
  // that tripped the ceiling; all subsequent elements push zero composite layers.
  EXPECT_LE(maskCompositeLayerPushes,
            static_cast<int>(RendererCssMaskWorkBudget::kMaxMaskCompositePassesPerFrame) + 1);
}

TEST_F(RendererDriverTest, BackendMaskCompositeRejectionStopsRemainingCompositePasses) {
  std::string maskList = "url(#m)";
  for (int i = 1; i < 16; ++i) {
    maskList += ", none";
  }
  std::string body =
      R"svg(<defs><mask id="m"><rect width="4" height="4" fill="white"/></mask></defs>)svg";
  body += "<style>rect.host { mask-image: " + maskList + "; mask-composite: intersect; }</style>";
  for (int i = 0; i < 16; ++i) {
    body += R"svg(<rect class="host" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  RendererCssMaskWorkBudget budget;
  ::testing::NiceMock<MockRendererInterface> mockRenderer;
  ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

  int maskCompositeLayerPushes = 0;
  ON_CALL(mockRenderer, pushMaskCompositeLayer(_)).WillByDefault([&](MaskComposite) {
    ++maskCompositeLayerPushes;
    if (maskCompositeLayerPushes >= 3) {
      budget.rejectMaskComposites();
    }
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.maskCompositeExhausted);
  // 3 pushes up to rejection plus 1 fail-closed clear on the tripping element; all remaining
  // layers and subsequent elements push zero composite layers.
  EXPECT_EQ(maskCompositeLayerPushes, 4);
}

/// A layer that reports a failure may have drawn a part of itself, so the driver clears the mask.
TEST_F(RendererDriverTest, FailedFirstMaskLayerClearsTheMask) {
  // The middle of this gradient is too far from the origin for the float coordinates of a draw.
  SVGDocument document = makeDocument(
      R"svg(<rect width="8" height="8" style="mask-image: linear-gradient(white 60%, transparent);
                  mask-size: 1e25px 1e25px; mask-position: center"/>)svg",
      Vector2i(16, 16));
  EXPECT_CALL(renderer, pushMaskCompositeLayer(MaskComposite::Intersect)).Times(1);
  driver.draw(document);
}

TEST_F(RendererDriverTest, CssMaskGradientExhaustionSkipsSubsequentMaskPassesAndDraws) {
  // The first rect needs more gradient stops than the frame has left. Every later CSS-masked rect
  // must then be hidden without opening a mask or a filter layer, although it would fit.
  const std::string stops = AlternatingGradientStops(32);
  std::string body = "<defs><filter id=\"noop\"><feOffset dx=\"0\" dy=\"0\"/></filter></defs>";
  body += "<style>rect.big { mask-image: linear-gradient(" + stops +
          "); } rect.small { mask-image: linear-gradient(white, transparent); }</style>";
  body += R"svg(<rect class="big" width="16" height="16" fill="red"/>)svg";
  for (int i = 0; i < 64; ++i) {
    body += R"svg(<rect class="small" filter="url(#noop)" width="8" height="8" fill="green"/>)svg";
  }

  SVGDocument document = makeDocument(body, Vector2i(16, 16));
  RendererCssMaskWorkBudget budget;
  budget.remainingGradientStops = 31;
  ::testing::NiceMock<MockRendererInterface> mockRenderer;
  ON_CALL(mockRenderer, cssMaskWorkBudget()).WillByDefault(testing::Return(&budget));

  int maskPushes = 0;
  ON_CALL(mockRenderer, pushMask(_)).WillByDefault([&](const std::optional<Box2d>&) {
    ++maskPushes;
  });
  ON_CALL(mockRenderer, pushMask(_, _)).WillByDefault([&](const std::optional<Box2d>&, MaskType) {
    ++maskPushes;
  });
  ON_CALL(mockRenderer, pushMask(_, _, _)).WillByDefault(testing::InvokeWithoutArgs([&] {
    ++maskPushes;
  }));

  int filterPushes = 0;
  ON_CALL(mockRenderer, pushFilterLayer(_, _)).WillByDefault(testing::InvokeWithoutArgs([&] {
    ++filterPushes;
  }));

  int pathDraws = 0;
  ON_CALL(mockRenderer, drawPath(_, _)).WillByDefault([&](const PathShape&, const StrokeParams&) {
    ++pathDraws;
  });
  int rectDraws = 0;
  ON_CALL(mockRenderer, drawRect(_, _)).WillByDefault([&](const Box2d&, const StrokeParams&) {
    ++rectDraws;
  });

  RendererDriver::SecurityStats stats;
  RendererDriver boundedDriver(mockRenderer, /*verbose=*/false, &stats);
  boundedDriver.draw(document);

  EXPECT_TRUE(stats.cssMaskWorkRejected);
  EXPECT_TRUE(budget.gradientStopsExhausted);
  EXPECT_EQ(maskPushes, 0);
  EXPECT_EQ(filterPushes, 0);
  EXPECT_EQ(pathDraws, 0);
  EXPECT_EQ(rectDraws, 0);
}

TEST_F(RendererDriverTest, FirstLineOpacityAppliesToDescendantTspanDuringDraw) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      #zero::first-line { opacity: 0; }
      #composed::first-line { opacity: 0.5; }
    </style>
    <text id="zero" x="10" y="40" font-family="sans-serif" font-size="24"><tspan>Zero</tspan></text>
    <text id="composed" x="10" y="80" font-family="sans-serif" font-size="24"><tspan opacity="0.4">Half</tspan></text>
  )svg",
                                      Vector2i(200, 100));

  std::optional<double> zeroOpacity;
  std::optional<double> halfOpacity;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* zeroSpan = FindSpanWithText(text, "Zero")) {
              zeroOpacity = zeroSpan->opacity;
            }
            if (const auto* halfSpan = FindSpanWithText(text, "Half")) {
              halfOpacity = halfSpan->opacity;
            }
          });

  driver.draw(document);

  EXPECT_THAT(zeroOpacity, testing::Optional(testing::DoubleNear(0.0, 1e-6)));
  EXPECT_THAT(halfOpacity, testing::Optional(testing::DoubleNear(0.2, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLetterPseudoStylePreservesUseOccurrencePaintAndFont) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { font-weight: bold; }
    </style>
    <defs>
      <text id="t" x="10" y="60" font-family="sans-serif">Hello</text>
    </defs>
    <use href="#t" fill="red" font-size="30"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<components::ResolvedPaintServer> firstFill;
  std::optional<components::ResolvedPaintServer> restFill;
  std::optional<int> firstWeight;
  std::optional<int> restWeight;
  std::optional<double> firstFontSize;
  std::optional<double> restFontSize;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstFill = h->resolvedFill;
              firstWeight = h->fontWeight;
              firstFontSize = h->fontSize.value;
            }
            if (const auto* ello = FindSpanWithText(text, "ello")) {
              restFill = ello->resolvedFill;
              restWeight = ello->fontWeight;
              restFontSize = ello->fontSize.value;
            }
          });

  driver.draw(document);

  const PaintServer::Solid kRed(css::Color(css::RGBA(255, 0, 0, 255)));
  EXPECT_THAT(firstFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
  EXPECT_THAT(restFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
  EXPECT_THAT(firstWeight, testing::Optional(700));
  EXPECT_THAT(restWeight, testing::Optional(400));
  EXPECT_THAT(firstFontSize, testing::Optional(testing::DoubleNear(30.0, 1e-6)));
  EXPECT_THAT(restFontSize, testing::Optional(testing::DoubleNear(30.0, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLetterRelativeFontSizeResolvesAgainstUseOccurrenceFont) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { font-size: 200%; }
    </style>
    <defs>
      <text id="t" x="10" y="60" font-family="sans-serif">Hello</text>
    </defs>
    <use href="#t" font-size="30"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<double> firstFontSize;
  std::optional<double> restFontSize;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstFontSize = h->fontSize.value;
            }
            if (const auto* ello = FindSpanWithText(text, "ello")) {
              restFontSize = ello->fontSize.value;
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstFontSize, testing::Optional(testing::DoubleNear(60.0, 1e-6)));
  EXPECT_THAT(restFontSize, testing::Optional(testing::DoubleNear(30.0, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLineWrapTrimmingIsIndependentPerUseOccurrence) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { inline-size: 80px; }
      text::first-line { fill: red; }
    </style>
    <defs>
      <text id="t" x="10" y="40" font-family="sans-serif">aaa bbb ccc</text>
    </defs>
    <use href="#t" font-size="24"/>
    <use href="#t" y="60" font-size="6"/>
  )svg",
                                      Vector2i(200, 140));

  struct DrawRecord {
    std::size_t styledSpanCount = 0;
    std::size_t unstyledSpanCount = 0;
  };
  std::vector<DrawRecord> draws;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            DrawRecord record;
            for (const auto& span : text.spans) {
              if (span.pseudoStyle) {
                ++record.styledSpanCount;
              } else {
                ++record.unstyledSpanCount;
              }
            }
            draws.push_back(record);
          });

  driver.draw(document);

  ASSERT_THAT(draws, SizeIs(2));
  EXPECT_GE(draws[0].styledSpanCount, 1u);
  EXPECT_GE(draws[0].unstyledSpanCount, 1u);
  EXPECT_GE(draws[1].styledSpanCount, 1u);
  EXPECT_EQ(draws[1].unstyledSpanCount, 0u);

  const auto textElement = document.querySelector("#t");
  ASSERT_THAT(textElement, testing::Optional(testing::_));
  const auto* sharedText = textElement->entityHandle().try_get<components::ComputedTextComponent>();
  ASSERT_THAT(sharedText, testing::NotNull());
  EXPECT_TRUE(sharedText->needsWrappedFirstLineTrim);
}

TEST_F(RendererDriverTest, FirstLetterVarResolvesAgainstUseOccurrenceCustomProperties) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { fill: var(--line-accent); }
      text::first-letter { fill: var(--accent, blue); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">Hello</text>
    </defs>
    <use href="#t" style="--accent: red; --line-accent: green"/>
    <use href="#t" y="40"/>
  )svg",
                                      Vector2i(200, 120));

  std::vector<components::ResolvedPaintServer> firstLetterFills;
  std::vector<components::ResolvedPaintServer> restFills;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterFills.push_back(h->resolvedFill);
            }
            if (const auto* ello = FindSpanWithText(text, "ello")) {
              restFills.push_back(ello->resolvedFill);
            }
          });

  driver.draw(document);

  const PaintServer::Solid kRed(css::Color(css::RGBA(255, 0, 0, 255)));
  const PaintServer::Solid kGreen(css::Color(css::RGBA(0, 128, 0, 255)));
  const PaintServer::Solid kBlue(css::Color(css::RGBA(0, 0, 255, 255)));
  const PaintServer::Solid kBlack(css::Color(css::RGBA(0, 0, 0, 255)));
  ASSERT_THAT(firstLetterFills, SizeIs(2));
  ASSERT_THAT(restFills, SizeIs(2));
  EXPECT_THAT(firstLetterFills[0], testing::VariantWith<PaintServer::Solid>(kRed));
  EXPECT_THAT(firstLetterFills[1], testing::VariantWith<PaintServer::Solid>(kBlue));
  EXPECT_THAT(restFills[0], testing::VariantWith<PaintServer::Solid>(kGreen));
  EXPECT_THAT(restFills[1], testing::VariantWith<PaintServer::Solid>(kBlack));
}

TEST_F(RendererDriverTest, FirstLetterDecorationInheritsFirstLineStyleOnUseOccurrence) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { fill: blue; font-size: 40px; }
      text::first-letter { text-decoration: underline; }
    </style>
    <defs>
      <text id="t" x="10" y="60" font-family="sans-serif">Hello</text>
    </defs>
    <use href="#t" fill="red" font-size="30"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<components::ResolvedPaintServer> underlineFill;
  std::optional<double> underlineFontSize;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H"); h && h->decorations) {
              for (const auto& origin : h->decorations->origins()) {
                if (origin.lines == TextDecoration::Underline) {
                  underlineFill = origin.fill;
                  if (origin.font) {
                    underlineFontSize = origin.font->usedSizePx;
                  }
                }
              }
            }
          });

  driver.draw(document);

  const PaintServer::Solid kBlue(css::Color(css::RGBA(0, 0, 255, 255)));
  EXPECT_THAT(underlineFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kBlue)));
  EXPECT_THAT(underlineFontSize, testing::Optional(testing::DoubleNear(40.0, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLineVarPreservesDescendantTspanFillOnUseOccurrence) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { fill: var(--accent, red); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">
        <tspan fill="blue">Hello</tspan><tspan>World</tspan>
      </text>
    </defs>
    <use href="#t" style="--accent: green"/>
  )svg",
                                      Vector2i(220, 100));

  std::optional<components::ResolvedPaintServer> helloFill;
  std::optional<components::ResolvedPaintServer> worldFill;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* hello = FindSpanWithText(text, "Hello")) {
              helloFill = hello->resolvedFill;
            }
            if (const auto* world = FindSpanWithText(text, "World")) {
              worldFill = world->resolvedFill;
            }
          });

  driver.draw(document);

  const PaintServer::Solid kBlue(css::Color(css::RGBA(0, 0, 255, 255)));
  const PaintServer::Solid kGreen(css::Color(css::RGBA(0, 128, 0, 255)));
  EXPECT_THAT(helloFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kBlue)));
  EXPECT_THAT(worldFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kGreen)));
}

TEST_F(RendererDriverTest, PseudoOpacityVarsRefreshPerUseOccurrence) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { opacity: var(--line-alpha, 1); }
      text::first-letter { opacity: var(--alpha, 1); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">Hello</text>
    </defs>
    <use href="#t" style="--alpha: 0"/>
    <use href="#t" y="30" style="--line-alpha: 0.5; --alpha: 0.4"/>
    <use href="#t" y="60"/>
  )svg",
                                      Vector2i(200, 150));

  std::vector<double> firstLetterOpacities;
  std::vector<double> restOpacities;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterOpacities.push_back(h->opacity);
            }
            if (const auto* ello = FindSpanWithText(text, "ello")) {
              restOpacities.push_back(ello->opacity);
            }
          });

  driver.draw(document);

  using testing::DoubleNear;
  EXPECT_THAT(
      firstLetterOpacities,
      testing::ElementsAre(DoubleNear(0.0, 1e-6), DoubleNear(0.2, 1e-6), DoubleNear(1.0, 1e-6)));
  EXPECT_THAT(restOpacities, testing::ElementsAre(DoubleNear(1.0, 1e-6), DoubleNear(0.5, 1e-6),
                                                  DoubleNear(1.0, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLineCustomPropertyOnlyLayerFlowsIntoFirstLetterOnUseOccurrence) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { --accent: red; }
      text::first-letter { fill: var(--accent, blue); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">Hello</text>
    </defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<components::ResolvedPaintServer> firstLetterFill;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterFill = h->resolvedFill;
            }
          });

  driver.draw(document);

  const PaintServer::Solid kRed(css::Color(css::RGBA(255, 0, 0, 255)));
  EXPECT_THAT(firstLetterFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
}

TEST_F(RendererDriverTest,
       DescendantCustomPropertyOverridesFirstLineCustomPropertyOnUseOccurrence) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { --accent: red; font-weight: bold; }
      text::first-letter { fill: var(--accent, blue); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">
        <tspan style="--accent: green">Hello</tspan>
      </text>
    </defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<components::ResolvedPaintServer> firstLetterFill;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterFill = h->resolvedFill;
            }
          });

  driver.draw(document);

  const PaintServer::Solid kGreen(css::Color(css::RGBA(0, 128, 0, 255)));
  EXPECT_THAT(firstLetterFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kGreen)));
}

TEST_F(RendererDriverTest, OccurrenceResolvedDecorationCreatesAndClearsOrigins) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { text-decoration: var(--line-dec, underline); }
      text::first-letter { text-decoration: var(--dec, none); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">Hello</text>
    </defs>
    <use href="#t" style="--dec: overline; --line-dec: none"/>
    <use href="#t" y="40"/>
  )svg",
                                      Vector2i(200, 120));

  std::vector<TextDecoration> firstLetterDecorations;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterDecorations.push_back(h->textDecoration);
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstLetterDecorations,
              testing::ElementsAre(TextDecoration::Overline, TextDecoration::Underline));
}

TEST_F(RendererDriverTest, ZeroSpecificityWhereRulePreservesDescendantPrecedenceOverFirstLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      :where(tspan) { fill: blue; }
      text::first-line { fill: red; }
    </style>
    <text x="10" y="50" font-family="sans-serif" font-size="24"><tspan>Hello</tspan></text>
  )svg",
                                      Vector2i(200, 100));

  std::optional<components::ResolvedPaintServer> helloFill;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* hello = FindSpanWithText(text, "Hello")) {
              helloFill = hello->resolvedFill;
            }
          });

  driver.draw(document);

  const PaintServer::Solid kBlue(css::Color(css::RGBA(0, 0, 255, 255)));
  EXPECT_THAT(helloFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kBlue)));
}

TEST_F(RendererDriverTest, FirstLetterBaselineShiftAppliesOnTextRootSpan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { baseline-shift: 10px; }
    </style>
    <text x="10" y="50" font-family="sans-serif" font-size="24">Hello</text>
  )svg",
                                      Vector2i(200, 100));

  std::optional<Lengthd> firstLetterShift;
  std::optional<Lengthd> restShift;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterShift = h->baselineShift;
            }
            if (const auto* ello = FindSpanWithText(text, "ello")) {
              restShift = ello->baselineShift;
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstLetterShift, testing::Optional(Lengthd(10, Lengthd::Unit::Px)));
  EXPECT_THAT(restShift, testing::Optional(Lengthd(0, Lengthd::Unit::None)));
}

TEST_F(RendererDriverTest, FirstLineDecorationOnUseResolvesAgainstTextRootNotTspan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { text-decoration: var(--line-dec); }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">
        <tspan style="--line-dec: overline; fill: blue">Hello</tspan>
      </text>
    </defs>
    <use href="#t" style="--line-dec: underline" fill="red"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<TextDecoration> decoration;
  std::optional<components::ResolvedPaintServer> decorationFill;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* hello = FindSpanWithText(text, "Hello"); hello && hello->decorations) {
              decoration = hello->textDecoration;
              for (const auto& origin : hello->decorations->origins()) {
                if (origin.lines == TextDecoration::Underline) {
                  decorationFill = origin.fill;
                }
              }
            }
          });

  driver.draw(document);

  const PaintServer::Solid kRed(css::Color(css::RGBA(255, 0, 0, 255)));
  EXPECT_THAT(decoration, testing::Optional(TextDecoration::Underline));
  EXPECT_THAT(decorationFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterVarStagesPatternFillAndStroke) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter {
        fill: var(--paint, red);
        stroke: var(--stroke-paint, none);
        stroke-width: 2;
      }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="24">Hello</text>
    </defs>
    <use href="#t" style="--paint: url(#p); --stroke-paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> fillSlot;
  std::optional<std::size_t> strokeSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              fillSlot = h->fillPatternSlot;
              strokeSlot = h->strokePatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(fillSlot, testing::Optional(testing::_));
  EXPECT_THAT(strokeSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, FirstLineRelativeLengthResolvesAgainstOccurrenceTextRootNotTspan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { letter-spacing: 1em; }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="20">
        <tspan font-size="10">Hello</tspan>
      </text>
    </defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<double> letterSpacingPx;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* hello = FindSpanWithText(text, "Hello")) {
              letterSpacingPx = hello->letterSpacingPx;
            }
          });

  driver.draw(document);

  EXPECT_THAT(letterSpacingPx, testing::Optional(testing::DoubleNear(20.0, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLineRelativeLengthUsesFirstLineFontSizeWhenTspanOverridesFontSize) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { font-size: 40px; letter-spacing: 1em; }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif" font-size="20">
        <tspan font-size="10">Hello</tspan>
      </text>
    </defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<double> letterSpacingPx;
  std::optional<Lengthd> fontSize;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* hello = FindSpanWithText(text, "Hello")) {
              letterSpacingPx = hello->letterSpacingPx;
              fontSize = hello->fontSize;
            }
          });

  driver.draw(document);

  EXPECT_THAT(letterSpacingPx, testing::Optional(testing::DoubleNear(40.0, 1e-6)));
  EXPECT_THAT(fontSize, testing::Optional(Lengthd(10.0, Lengthd::Unit::Px)));
}

TEST_F(RendererDriverTest, DescendantExplicitInheritAndUnsetResolveThroughFirstLineAndFirstLetter) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { fill: red; font-size: 24px; line-height: 40px; }
      text::first-letter { fill: inherit; font-size: 200%; }
    </style>
    <text x="10" y="50" font-family="sans-serif" font-size="12" fill="blue">
      <tspan fill="inherit" font-size="inherit" style="line-height: inherit">Hello</tspan>
      <tspan style="fill: unset">World</tspan>
      <tspan fill="green">Stay</tspan>
    </text>
  )svg",
                                      Vector2i(300, 100));

  std::optional<components::ResolvedPaintServer> firstLetterFill;
  std::optional<Lengthd> firstLetterFontSize;
  std::optional<components::ResolvedPaintServer> elloFill;
  std::optional<double> elloLineHeightPx;
  std::optional<components::ResolvedPaintServer> worldFill;
  std::optional<components::ResolvedPaintServer> stayFill;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterFill = h->resolvedFill;
              firstLetterFontSize = h->fontSize;
            }
            if (const auto* ello = FindSpanWithText(text, "ello")) {
              elloFill = ello->resolvedFill;
              elloLineHeightPx = ello->pseudoLineHeightPx;
            }
            if (const auto* world = FindSpanWithText(text, "World")) {
              worldFill = world->resolvedFill;
            }
            if (const auto* stay = FindSpanWithText(text, "Stay")) {
              stayFill = stay->resolvedFill;
            }
          });

  driver.draw(document);

  const PaintServer::Solid kRed(css::Color(css::RGBA(255, 0, 0, 255)));
  const PaintServer::Solid kGreen(css::Color(css::RGBA(0, 128, 0, 255)));
  EXPECT_THAT(firstLetterFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
  EXPECT_THAT(firstLetterFontSize, testing::Optional(Lengthd(48.0, Lengthd::Unit::Px)));
  EXPECT_THAT(elloFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
  EXPECT_THAT(elloLineHeightPx, testing::Optional(testing::DoubleNear(40.0, 1e-6)));
  EXPECT_THAT(worldFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kRed)));
  EXPECT_THAT(stayFill, testing::Optional(testing::VariantWith<PaintServer::Solid>(kGreen)));
}

TEST_F(RendererDriverTest, MultipleUseOccurrencesWithPseudoStylePreserveRelativePositionLists) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: red; }
    </style>
    <defs>
      <text id="t" x="1em" y="50" font-family="sans-serif">Ab</text>
    </defs>
    <use href="#t" font-size="20"/>
    <use href="#t" font-size="40"/>
  )svg",
                                      Vector2i(200, 100));

  std::vector<double> firstLetterX;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* a = FindSpanWithText(text, "A")) {
              if (!a->xList.empty() && a->xList[0].has_value()) {
                firstLetterX.push_back(a->xList[0]->value);
              }
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstLetterX, testing::ElementsAre(testing::DoubleNear(20.0, 1e-6),
                                                 testing::DoubleNear(40.0, 1e-6)));
}

TEST_F(RendererDriverTest, FirstLetterDecorationThicknessUsesPseudoFontMetrics) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { font-family: BaseFace; font-size: 20px; }
      text::first-letter {
        font-family: OtherFace;
        text-decoration: underline;
        text-decoration-thickness: 1cap;
      }
    </style>
    <text id="t" x="10" y="50">Hello</text>
  )svg",
                                      Vector2i(200, 100));

  std::optional<double> thicknessPx;
  EXPECT_CALL(renderer, beginFrame(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, endFrame()).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H"); h && h->decorations) {
              for (const auto& origin : h->decorations->origins()) {
                if (origin.thickness.kind == TextDecorationThickness::Kind::Length) {
                  thicknessPx = origin.thickness.value.value;
                }
              }
            }
          });

  // First draw builds the render tree and initializes TextEngine.
  driver.draw(document);

  // Override FontMetricsProvider with distinct cap-heights for OtherFace vs BaseFace, then redraw.
  Registry& registry = document.registry();
  auto resolveForProps = [](const Registry&, Entity, const PropertyRegistry& props, const Box2d&) {
    FontMetrics fm = FontMetrics::DefaultsWithFontSize(20.0);
    const auto families = props.fontFamily.get().value();
    const bool isOtherFace = !families.empty() && std::string_view(families.front()) == "OtherFace";
    fm.capUnitInEm = isOtherFace ? 0.8 : 0.4;
    return fm;
  };
  auto resolveEntity = [](const Registry&, Entity, const Box2d&) {
    FontMetrics fm = FontMetrics::DefaultsWithFontSize(20.0);
    fm.capUnitInEm = 0.4;
    return fm;
  };
  registry.ctx().erase<FontMetricsProvider>();
  registry.ctx().emplace<FontMetricsProvider>(
      FontMetricsProvider{resolveEntity, resolveEntity, resolveForProps});

  thicknessPx.reset();
  driver.draw(document);

  EXPECT_THAT(thicknessPx, testing::Optional(testing::DoubleNear(16.0, 1e-4)));
}

TEST_F(RendererDriverTest, UseOccurrenceIntroducingInlineSizeTrimsFirstLinePseudoStyle) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { font-size: 12px; inline-size: var(--width, 0px); }
      text::first-line { fill: red; }
    </style>
    <defs>
      <text id="t" x="10" y="50" font-family="sans-serif">aaaaaaaaaa bbbbbbbbbb</text>
    </defs>
    <use href="#t" style="--width: 40px"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<bool> firstHasFirstLine;
  std::optional<bool> secondHasFirstLine;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (text.spans.size() >= 2) {
              firstHasFirstLine = text.spans[0].hasFirstLinePseudoStyle;
              secondHasFirstLine = text.spans[1].hasFirstLinePseudoStyle;
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstHasFirstLine, testing::Optional(true));
  EXPECT_THAT(secondHasFirstLine, testing::Optional(false));
}

TEST_F(RendererDriverTest, FirstLinePseudoSpansShareResolvedStrokeDashArray) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { stroke: black; stroke-dasharray: 4 2 6 3; }
      text::first-line { fill: red; }
      .n { stroke-dasharray: none; }
    </style>
    <text x="10" y="50">A<tspan class="n">x</tspan>B<tspan class="n">y</tspan>C</text>
  )svg",
                                      Vector2i(200, 100));

  const std::vector<double>* dashA = nullptr;
  const std::vector<double>* dashB = nullptr;
  const std::vector<double>* dashC = nullptr;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* a = FindSpanWithText(text, "A")) {
              dashA = a->strokeDashArray.get();
            }
            if (const auto* b = FindSpanWithText(text, "B")) {
              dashB = b->strokeDashArray.get();
            }
            if (const auto* c = FindSpanWithText(text, "C")) {
              dashC = c->strokeDashArray.get();
            }
          });

  driver.draw(document);

  ASSERT_THAT(dashA, testing::NotNull());
  EXPECT_EQ(dashB, dashA);
  EXPECT_EQ(dashC, dashA);
}

/// Text of the root between child elements makes one span each. All of them have the same style, so
/// a long dash list must not be converted again for each of them.
TEST_F(RendererDriverTest, FirstLineStrokeLengthsOfUseOccurrenceAreResolvedOncePerStyle) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr int kPieces = 20;
  std::string text;
  for (int i = 0; i < kPieces; ++i) {
    text += "A<tspan id=\"n" + std::to_string(i) + "\">b</tspan>";
  }
  SVGDocument document = makeDocument(R"svg(
    <style>
      #t { stroke: black; }
      #t::first-line { stroke-dasharray: 4 2; }
    </style>
    <defs><text id="t" x="10" y="50">)svg" +
                                          text +
                                          R"svg(</text></defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::vector<std::vector<double>> dashesOfRootSpans;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& drawn, const TextParams&) {
            for (const auto& span : drawn.spans) {
              if (span.text.str().substr(span.start, span.end - span.start) == "A") {
                dashesOfRootSpans.push_back(span.strokeDashArray ? *span.strokeDashArray
                                                                 : std::vector<double>());
              }
            }
          });

  driver.draw(document);

  EXPECT_THAT(dashesOfRootSpans,
              AllOf(SizeIs(kPieces), testing::Each(testing::ElementsAre(4.0, 2.0))));
  // One style for the root and one for each child element.
  EXPECT_THAT(driver.textPreparationStatsForTesting().strokeLengthResolutions,
              testing::Eq(static_cast<std::size_t>(kPieces) + 1u));
}

/// A full decoration font cache has nothing to drop while its document is drawn, so it must not be
/// searched again for each further element.
TEST_F(RendererDriverTest, FullDecorationFontCacheIsSearchedOncePerFrame) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The cache holds 2048 elements.
  constexpr int kElements = 2100;
  std::string text;
  for (int i = 0; i < kElements; ++i) {
    text += "<tspan class=\"d\">a</tspan>";
  }
  SVGDocument document = makeDocument(R"svg(
    <style>.d { text-decoration: underline; }</style>
    <text x="10" y="50">)svg" + text + R"svg(</text>
  )svg",
                                      Vector2i(200, 100));

  int decoratedSpans = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& drawn, const TextParams&) {
            for (const auto& span : drawn.spans) {
              decoratedSpans += span.textDecoration == TextDecoration::Underline ? 1 : 0;
            }
          });

  driver.draw(document);

  EXPECT_THAT(decoratedSpans, testing::Eq(kElements));
  EXPECT_THAT(driver.textPreparationStatsForTesting().decorationCacheSweeps, testing::Eq(1u));
}

TEST_F(RendererDriverTest, FirstLetterDeferredStrokeWidthUsesPseudoFontMetrics) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text { font-family: BaseFace; font-size: 20px; stroke: black; }
      text::first-letter { font-family: OtherFace; stroke-width: calc(1ch + 1%); }
    </style>
    <text id="t" x="10" y="50">Hello</text>
  )svg",
                                      Vector2i(100, 100));

  std::optional<double> firstLetterStrokeWidth;
  EXPECT_CALL(renderer, beginFrame(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, endFrame()).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterStrokeWidth = h->strokeWidth;
            }
          });

  driver.draw(document);

  Registry& registry = document.registry();
  auto resolveForProps = [](const Registry&, Entity, const PropertyRegistry& props, const Box2d&) {
    FontMetrics fm = FontMetrics::DefaultsWithFontSize(20.0);
    const auto families = props.fontFamily.get().value();
    const bool isOtherFace = !families.empty() && std::string_view(families.front()) == "OtherFace";
    fm.chUnitInEm = isOtherFace ? 0.8 : 0.4;
    return fm;
  };
  auto resolveEntity = [](const Registry&, Entity, const Box2d&) {
    FontMetrics fm = FontMetrics::DefaultsWithFontSize(20.0);
    fm.chUnitInEm = 0.4;
    return fm;
  };
  registry.ctx().erase<FontMetricsProvider>();
  registry.ctx().emplace<FontMetricsProvider>(
      FontMetricsProvider{resolveEntity, resolveEntity, resolveForProps});

  ParseWarningSink warnings;
  const auto textEl = document.querySelector("#t");
  ASSERT_THAT(textEl, testing::Optional(testing::_));
  components::StyleSystem().computeTextPseudoStylesForEntity(
      registry, textEl->entityHandle().entity(), warnings);
  components::TextSystem().instantiateComputedComponent(textEl->entityHandle(), warnings);

  firstLetterStrokeWidth.reset();
  driver.draw(document);

  // 1ch at 20px with OtherFace (0.8) = 16px, plus 1% of 100x100 viewBox = 1px -> 17px.
  EXPECT_THAT(firstLetterStrokeWidth, testing::Optional(testing::DoubleNear(17.0, 1e-4)));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterPatternOnlyInstantiatesParticipatingSpan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: url(#p); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan>First</tspan><tspan>Second</tspan><tspan>Third</tspan></text>
    </defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> firstLetterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* f = FindSpanWithText(text, "F")) {
              firstLetterPatternSlot = f->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstLetterPatternSlot, testing::Optional(testing::_));

  // Only the participating shadow <tspan> ("First") should instantiate OffscreenFirstLetterFill.
  int shadowFirstLetterBranches = 0;
  Registry& registry = document.registry();
  for (auto view = registry.view<const components::ShadowEntityComponent,
                                 const components::OffscreenShadowTreeComponent>();
       const Entity entity : view) {
    const auto& offscreen = view.get<const components::OffscreenShadowTreeComponent>(entity);
    for (const auto& [branchType, ref] : offscreen.branches()) {
      (void)ref;
      if (branchType == components::ShadowBranchType::OffscreenFirstLetterFill) {
        ++shadowFirstLetterBranches;
      }
    }
  }
  EXPECT_EQ(shadowFirstLetterBranches, 1);
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterVarPatternOnTspanStagesValidSubtree) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan>Hello</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> firstLetterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterPatternSlot = h->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstLetterPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterInterleavedDirectTextAfterEmptyTspan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan/>A<tspan>B</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> firstLetterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* a = FindSpanWithText(text, "A")) {
              firstLetterPatternSlot = a->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(firstLetterPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterTrailingPunctuationSpanStagesPattern) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan style="--paint: red">A</tspan><tspan>!</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> punctuationPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* bang = FindSpanWithText(text, "!")) {
              punctuationPatternSlot = bang->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(punctuationPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterUnicodeOpeningPunctuationStagesPattern) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan style="--paint: red">&#x201C;</tspan><tspan>A</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> letterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* a = FindSpanWithText(text, "A")) {
              letterPatternSlot = a->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(letterPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterArmenianPunctuationStagesPattern) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan style="--paint: red">&#x055D;</tspan><tspan>A</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> letterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* a = FindSpanWithText(text, "A")) {
              letterPatternSlot = a->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(letterPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterCollapsedNewlineBeforeTspanStagesPattern) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50">
        <tspan>A</tspan>
      </text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> letterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* a = FindSpanWithText(text, "A")) {
              letterPatternSlot = a->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(letterPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterSkipsConditionallyHiddenTspan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan requiredExtensions="">A</tspan><tspan>B</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> letterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* b = FindSpanWithText(text, "B")) {
              letterPatternSlot = b->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(letterPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, LightTreeEffectTspanPreservesFirstLinePatternFill) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-line { fill: url(#p); }
    </style>
    <defs>
      <clipPath id="clip">
        <rect width="200" height="100"/>
      </clipPath>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
    </defs>
    <text x="10" y="50"><tspan clip-path="url(#clip)">Hello</tspan></text>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> clippedPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, pushClip(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, popClip()).Times(AtLeast(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* hello = FindSpanWithText(text, "Hello")) {
              clippedPatternSlot = hello->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(clippedPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterSplitGraphemeClusterStagesPattern) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan style="--paint: red">&#x1F1FA;</tspan><tspan>&#x1F1F8;</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> secondHalfPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* second = FindSpanWithText(text, "\xF0\x9F\x87\xB8")) {
              secondHalfPatternSlot = second->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(secondHalfPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterSkipsHiddenTextPathSubtree) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><textPath><tspan>A</tspan></textPath><tspan>B</tspan></text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> bPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* b = FindSpanWithText(text, "B")) {
              bPatternSlot = b->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(bPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, UseOccurrenceFirstLetterSkipsUnresolvedHrefTextPath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: var(--paint, red); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50">
        <textPath href="#missing"><tspan>A</tspan></textPath><tspan>B</tspan>
      </text>
    </defs>
    <use href="#t" style="--paint: url(#p)"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> bPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* b = FindSpanWithText(text, "B")) {
              bPatternSlot = b->fillPatternSlot;
            }
          });

  driver.draw(document);

  EXPECT_THAT(bPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, OccurrencePseudoPaintTreeSkipsNonPatternStrokeDasharrayReplay) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  std::string dasharray;
  for (int i = 0; i < 256; ++i) {
    if (i > 0) {
      dasharray += " ";
    }
    dasharray += "1 2";
  }
  std::string uses;
  for (int i = 0; i < 32; ++i) {
    uses += R"(<use href="#t"/>)";
  }
  const std::string svg = R"svg(
    <style>
      #t::first-line { stroke-dasharray: )svg" +
                          dasharray + R"svg(; }
      #tp::first-line { fill: var(--paint, red); stroke-dasharray: )svg" +
                          dasharray + R"svg(; }
    </style>
    <defs>
      <pattern id="pat" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="blue"/>
      </pattern>
      <text id="t" x="10" y="30">A</text>
      <text id="tp" x="10" y="60">B</text>
    </defs>
    )svg" + uses + R"svg(
    <use href="#tp" style="--paint: url(#pat)"/>
  )svg";

  SVGDocument document = makeDocument(svg, Vector2i(200, 100));

  std::optional<std::size_t> bPatternSlot;
  std::optional<std::size_t> componentWorkAtBeginFrame;
  EXPECT_CALL(renderer, beginFrame(_)).WillOnce([&](const RenderViewport&) {
    if (const auto* budget = document.registry().ctx().find<components::StyleResourceBudget>()) {
      componentWorkAtBeginFrame = budget->declarationComponentWork();
    }
  });
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* b = FindSpanWithText(text, "B")) {
              bPatternSlot = b->fillPatternSlot;
            }
          });

  driver.draw(document);

  ASSERT_THAT(componentWorkAtBeginFrame, testing::Optional(testing::_));
  // 32 <use> occurrences referencing a 512-entry stroke-dasharray would charge > 16,384 component
  // work units during paint-tree instantiation if not gated on pattern paint and paint-only mask.
  EXPECT_LT(*componentWorkAtBeginFrame, 4096u);
  EXPECT_THAT(bPatternSlot, testing::Optional(testing::_));
}

TEST_F(RendererDriverTest, FirstLineDecoratedSpansAndUsesCacheDecorationFontResolution) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  class CountingMissingFamilyProvider final : public FontFamilyProvider {
  public:
    std::vector<FontFamilyInfo> families() const override { return {}; }

    bool hasFamily(std::string_view family) const override {
      if (family.starts_with("MissingDec")) {
        ++missingFamilyCalls;
      }
      return false;
    }

    std::vector<uint8_t> loadFamilyData(std::string_view, const FontFaceRequest&) const override {
      return {};
    }

    mutable int missingFamilyCalls = 0;
  };

  std::string families;
  for (int i = 0; i < 16; ++i) {
    if (i > 0) {
      families += ", ";
    }
    families += "MissingDec" + std::to_string(i);
  }
  std::string spans;
  for (int i = 0; i < 24; ++i) {
    spans += "<tspan fill=\"rgb(" + std::to_string(i * 5) + ",0,0)\">" +
             static_cast<char>('A' + (i % 26)) + "</tspan>";
  }
  std::string uses;
  for (int i = 0; i < 6; ++i) {
    uses += R"(<use href="#t" y=")" + std::to_string(20 * (i + 1)) + R"("/>)";
  }
  const std::string svg = R"svg(
    <style>
      #t::first-line {
        text-decoration: underline;
        font-weight: bold;
        font-family: )svg" +
                          families + R"svg(, sans-serif;
      }
    </style>
    <text id="t" x="10" y="20">)svg" +
                          spans + R"svg(</text>
    )svg" + uses;

  SVGDocument document = makeDocument(svg, Vector2i(300, 200));
  Registry& registry = document.registry();
  CountingMissingFamilyProvider familyProvider;
  auto& fontManager = registry.ctx().contains<FontManager>()
                          ? registry.ctx().get<FontManager>()
                          : registry.ctx().emplace<FontManager>(registry);
  fontManager.setFontProvider(&familyProvider);

  bool collect = false;
  int decoratedSpanCount = 0;
  int decorationFontCalls = 0;
  // First draw initializes TextEngine and installs FontMetricsProvider.
  EXPECT_CALL(renderer, beginFrame(_)).Times(3);
  EXPECT_CALL(renderer, endFrame()).Times(3);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .Times(AtLeast(1))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (!collect) {
              return;
            }
            for (const auto& span : text.spans) {
              if (span.decorations && !span.decorations->origins().empty()) {
                ++decoratedSpanCount;
                if (span.decorations->origins()[0].font.has_value()) {
                  ++decorationFontCalls;
                }
              }
            }
          });
  driver.draw(document);

  auto* provider = registry.ctx().find<FontMetricsProvider>();
  ASSERT_THAT(provider, testing::NotNull());
  int resolveForPropsCalls = 0;
  auto original = provider->resolveForPropertiesReadOnly;
  provider->resolveForPropertiesReadOnly = [&](const Registry& reg, Entity entity,
                                               const PropertyRegistry& props,
                                               const Box2d& viewBox) -> FontMetrics {
    ++resolveForPropsCalls;
    return original(reg, entity, props, viewBox);
  };

  collect = true;
  familyProvider.missingFamilyCalls = 0;
  driver.draw(document);

  EXPECT_GE(decoratedSpanCount, 24);
  EXPECT_EQ(decorationFontCalls, decoratedSpanCount);
  EXPECT_GE(resolveForPropsCalls, 1);
  // Cached pseudo-decoration font/metrics resolution stays bounded instead of scanning 16 missing
  // families on each of the 24 light-tree spans and 6 <use> occurrences.
  EXPECT_LE(resolveForPropsCalls, 4);
  EXPECT_LE(familyProvider.missingFamilyCalls, 96);

  familyProvider.missingFamilyCalls = 0;
  driver.draw(document);
  EXPECT_EQ(familyProvider.missingFamilyCalls, 0);
}

TEST_F(RendererDriverTest, UseOccurrencePseudoStyleChargesPerDrawBudgetAcrossUnchangedDraws) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = makeDocument(R"svg(
    <style>
      text::first-letter { fill: url(#p); }
    </style>
    <defs>
      <pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">
        <rect width="4" height="4" fill="green"/>
      </pattern>
      <text id="t" x="10" y="50"><tspan>Hello</tspan></text>
    </defs>
    <use href="#t"/>
  )svg",
                                      Vector2i(200, 100));

  std::optional<std::size_t> firstLetterPatternSlot;
  EXPECT_CALL(renderer, beginFrame(_)).Times(3);
  EXPECT_CALL(renderer, endFrame()).Times(3);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillRepeatedly(testing::Return(true));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            if (const auto* h = FindSpanWithText(text, "H")) {
              firstLetterPatternSlot = h->fillPatternSlot;
            }
          });

  driver.draw(document);
  Registry& registry = document.registry();
  const auto* regBudget = registry.ctx().find<components::StyleResourceBudget>();
  ASSERT_THAT(regBudget, testing::NotNull());
  const std::size_t afterFirstDraw = regBudget->declarationByteWork();

  firstLetterPatternSlot.reset();
  driver.draw(document);
  firstLetterPatternSlot.reset();
  driver.draw(document);

  EXPECT_EQ(regBudget->declarationByteWork(), afterFirstDraw);
  EXPECT_FALSE(regBudget->rejected());
  EXPECT_THAT(firstLetterPatternSlot, testing::Optional(testing::_));

  auto pseudoView = registry.view<const components::ComputedTextPseudoStylesComponent>();
  ASSERT_NE(pseudoView.begin(), pseudoView.end());
  const Entity textRootEntity = *pseudoView.begin();
  const auto* computedStyle = registry.try_get<components::ComputedStyleComponent>(textRootEntity);
  ASSERT_THAT(computedStyle, testing::NotNull());
  ASSERT_THAT(computedStyle->properties(), testing::NotNull());

  components::StyleResourceBudget::Limits tightLimits;
  tightLimits.declarationByteWork = 1;
  components::StyleResourceBudget tightBudget(tightLimits);
  {
    const components::StyleResourceBudget::OwnerScope owner(tightBudget);
    const components::StyleResourceBudget::ActiveRegistryScope active(tightBudget, registry);
    const std::optional<PropertyRegistry> rejectedResult =
        components::StyleSystem::tryResolveOccurrencePseudoStyle(
            registry, textRootEntity, textRootEntity, textRootEntity, *computedStyle->properties(),
            /*hasFirstLine=*/false, /*hasFirstLetter=*/true, {}, {});
    EXPECT_THAT(rejectedResult, Eq(std::nullopt));
    EXPECT_TRUE(tightBudget.rejected());
  }
  EXPECT_FALSE(regBudget->rejected());
  EXPECT_EQ(regBudget->declarationByteWork(), afterFirstDraw);

  components::StyleResourceBudget defaultBudget;
  {
    const components::StyleResourceBudget::OwnerScope owner(defaultBudget);
    const components::StyleResourceBudget::ActiveRegistryScope active(defaultBudget, registry);
    const std::optional<PropertyRegistry> recoveredResult =
        components::StyleSystem::tryResolveOccurrencePseudoStyle(
            registry, textRootEntity, textRootEntity, textRootEntity, *computedStyle->properties(),
            /*hasFirstLine=*/false, /*hasFirstLetter=*/true, {}, {});
    EXPECT_THAT(recoveredResult, testing::Optional(testing::_));
    EXPECT_GT(defaultBudget.declarationByteWork(), 0u);
  }
  EXPECT_EQ(regBudget->declarationByteWork(), afterFirstDraw);
}

TEST_F(RendererDriverTest, UseOccurrenceTextWithoutPositionsHasNoPositionLists) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const std::string plainChars(20000, 'a');
  const std::string plainSvg = R"svg(
    <defs><text id="plain" font-size="0">)svg" +
                               plainChars + R"svg(</text></defs>
    <use href="#plain"/><use href="#plain"/><use href="#plain"/><use href="#plain"/>
  )svg";
  SVGDocument plainDoc = makeDocument(plainSvg, Vector2i(100, 100));
  int plainDrawCalls = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry&, const components::ComputedTextComponent&, const TextParams&) {
        ++plainDrawCalls;
      });
  driver.draw(plainDoc);
  const auto plainElement = plainDoc.querySelector("#plain");
  ASSERT_THAT(plainElement, testing::Optional(testing::_));
  const auto* plainComputed =
      plainElement->entityHandle().try_get<components::ComputedTextComponent>();
  ASSERT_THAT(plainComputed, testing::NotNull());
  EXPECT_FALSE(plainComputed->hasAuthoredPositionLists);
  EXPECT_EQ(plainDrawCalls, 4);
}

TEST_F(RendererDriverTest, UseOccurrenceTextCapsPositionedCopies) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const std::string posChars(100000, 'b');
  const std::string posSvg = R"svg(
    <defs><text id="pos" x="10" font-size="0">)svg" +
                             posChars + R"svg(</text></defs>
    <use href="#pos"/><use href="#pos"/><use href="#pos"/><use href="#pos"/><use href="#pos"/>
  )svg";
  SVGDocument posDoc = makeDocument(posSvg, Vector2i(100, 100));
  int cancelledDrawCalls = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(testing::AtMost(1));
  EXPECT_CALL(renderer, endFrame()).Times(testing::AtMost(1));
  EXPECT_CALL(renderer, setTransform(_)).Times(testing::AnyNumber());
  EXPECT_CALL(renderer, setPaint(_)).Times(testing::AnyNumber());
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry&, const components::ComputedTextComponent&, const TextParams&) {
        ++cancelledDrawCalls;
      });
  const RenderViewport viewport{.size = Vector2d(100, 100), .devicePixelRatio = 1.0};
  EXPECT_FALSE(driver.drawInterruptibly(posDoc, viewport, Transform2d(), []() { return true; }));
  EXPECT_EQ(cancelledDrawCalls, 0);

  ::testing::Mock::VerifyAndClearExpectations(&renderer);
  int posDrawCalls = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry&, const components::ComputedTextComponent&, const TextParams&) {
        ++posDrawCalls;
      });
  driver.draw(posDoc);
  const auto posElement = posDoc.querySelector("#pos");
  ASSERT_THAT(posElement, testing::Optional(testing::_));
  const auto* posComputed = posElement->entityHandle().try_get<components::ComputedTextComponent>();
  ASSERT_THAT(posComputed, testing::NotNull());
  EXPECT_TRUE(posComputed->hasAuthoredPositionLists);
  EXPECT_THAT(posDrawCalls, AllOf(testing::Ge(1), testing::Le(2)));
}

TEST_F(RendererDriverTest, UseOccurrenceTextChargesTextPathStorage) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The path takes at least 1.6 MB, so the 32 MB that a frame may copy hold at most 20 copies.
  constexpr std::size_t kPoints = 100000;
  constexpr int kUses = 40;
  std::string svg = "<defs><path id=\"line\" d=\"M0 0H1";
  for (std::size_t i = 2; i < kPoints; ++i) {
    svg += i % 2 == 0 ? "V1" : "V0";
  }
  svg += "\"/><text id=\"text\" x=\"10\"><textPath href=\"#line\">a</textPath></text></defs>";
  for (int i = 0; i < kUses; ++i) {
    svg += "<use href=\"#text\"/>";
  }
  SVGDocument document = makeDocument(svg, Vector2i(100, 100));

  int drawCalls = 0;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry&, const components::ComputedTextComponent&, const TextParams&) {
        ++drawCalls;
      });
  driver.draw(document);

  const auto element = document.querySelector("#text");
  ASSERT_THAT(element, testing::Optional(testing::_));
  const auto* computed = element->entityHandle().try_get<components::ComputedTextComponent>();
  ASSERT_THAT(computed, testing::NotNull());
  EXPECT_TRUE(computed->hasAuthoredPositionLists);
  std::vector<std::optional<std::size_t>> pathPointsOfSpans;
  for (const auto& span : computed->spans) {
    pathPointsOfSpans.push_back(span.pathSpline ? std::optional(span.pathSpline->points().size())
                                                : std::nullopt);
  }
  ASSERT_THAT(pathPointsOfSpans, testing::Contains(testing::Optional(testing::Ge(kPoints))));
  EXPECT_THAT(drawCalls, testing::AllOf(testing::Ge(1), testing::Le(20)));
}

TEST_F(RendererDriverTest, WrappedTextOverTheCopyLimitIsPreparedOnce) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Each character takes at least 100 bytes of position lists in a copy, so the text needs more
  // than the 32 MB that a frame may copy. The clipped spans are drawn in effect layers.
  const std::string characters(400000, 'b');
  SVGDocument document = makeDocument(R"svg(
    <style>#text::first-line { fill: red }</style>
    <clipPath id="clip"><path d="M0 0H50V50H0Z"/></clipPath>
    <text id="text" x="10" y="10" font-size="0" style="inline-size: 100px">)svg" +
                                          characters + R"svg(
      <tspan clip-path="url(#clip)">c</tspan>
      <tspan clip-path="url(#clip)">d</tspan>
      <tspan clip-path="url(#clip)">e</tspan>
    </text>
  )svg",
                                      Vector2i(100, 100));
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(testing::AnyNumber());
  EXPECT_CALL(renderer, setPaint(_)).Times(testing::AnyNumber());
  EXPECT_CALL(renderer, pushClip(_)).Times(AtLeast(3));
  EXPECT_CALL(renderer, popClip()).Times(AtLeast(3));
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([](Registry&, const components::ComputedTextComponent& text,
                         const TextParams&) { EXPECT_THAT(text.spans, testing::IsEmpty()); });
  driver.draw(document);
  EXPECT_EQ(driver.textPreparationStatsForTesting().fullElementStylePasses, 1u);
}

TEST_F(RendererDriverTest, PropagatesRenderingHintsToPaintAndTextParams) {
  SVGDocument document = makeDocument(R"svg(
    <g shape-rendering="optimizeSpeed" color-rendering="optimizeSpeed">
      <rect id="inherited" x="0" y="0" width="10" height="10" fill="green" />
      <rect id="override" x="10" y="0" width="10" height="10" fill="blue"
            shape-rendering="geometricPrecision" color-rendering="optimizeQuality" />
    </g>
  )svg",
                                      Vector2i(20, 10));

  PaintParams currentPaint;
  std::vector<PaintParams> paints;
  ON_CALL(renderer, setPaint(_)).WillByDefault([&](const PaintParams& paint) {
    currentPaint = paint;
  });
  ON_CALL(renderer, drawPath(_, _)).WillByDefault([&](const PathShape&, const StrokeParams&) {
    paints.push_back(currentPaint);
  });
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(renderer, setPaint(_)).Times(AtLeast(2));
  EXPECT_CALL(renderer, drawPath(_, _)).Times(2);

  driver.draw(document);
  ASSERT_THAT(paints, SizeIs(2));
  EXPECT_THAT(paints[0], AllOf(Field(&PaintParams::shapeRendering, ShapeRendering::OptimizeSpeed),
                               Field(&PaintParams::colorRendering, ColorRendering::OptimizeSpeed)));
  EXPECT_THAT(paints[1],
              AllOf(Field(&PaintParams::shapeRendering, ShapeRendering::GeometricPrecision),
                    Field(&PaintParams::colorRendering, ColorRendering::OptimizeQuality)));

  SVGDocument textDoc = makeDocument(R"svg(
    <g text-rendering="optimizeLegibility" color-rendering="optimizeSpeed">
      <text x="10" y="20">hi</text>
      <text x="10" y="40" text-rendering="optimizeSpeed"
            color-rendering="optimizeQuality">yo</text>
    </g>
  )svg",
                                     Vector2i(80, 60));

  MockRendererInterface textRenderer;
  RendererDriver textDriver(textRenderer);
  std::vector<TextParams> textParams;
  ON_CALL(textRenderer, drawText(_, _, _))
      .WillByDefault([&](Registry&, const components::ComputedTextComponent&,
                         const TextParams& params) { textParams.push_back(params); });
  EXPECT_CALL(textRenderer, beginFrame(_)).Times(1);
  EXPECT_CALL(textRenderer, endFrame()).Times(1);
  EXPECT_CALL(textRenderer, setTransform(_)).Times(AtLeast(1));
  EXPECT_CALL(textRenderer, setPaint(_)).Times(AtLeast(2));
  EXPECT_CALL(textRenderer, drawText(_, _, _)).Times(2);

  textDriver.draw(textDoc);
  ASSERT_THAT(textParams, SizeIs(2));
  EXPECT_THAT(textParams[0],
              AllOf(Field(&TextParams::textRendering, TextRendering::OptimizeLegibility),
                    Field(&TextParams::colorRendering, ColorRendering::OptimizeSpeed)));
  EXPECT_THAT(textParams[1],
              AllOf(Field(&TextParams::textRendering, TextRendering::OptimizeSpeed),
                    Field(&TextParams::colorRendering, ColorRendering::OptimizeQuality)));
}

/// Matches the bounds of content that nothing is known about.
testing::Matcher<const Box2d&> IsUnbounded() {
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  return BoxEq(Vector2d(-kInfinity, -kInfinity), Vector2d(kInfinity, kInfinity));
}

class RendererDriverFilterInputTest : public RendererDriverTest {
protected:
  /// The content bounds of each filter layer that drawing \p content opens, in order. `$F` in
  /// \p content stands for a style with \p functions.
  std::vector<std::optional<Box2d>> contentBounds(
      std::string content, std::string_view functions = "drop-shadow(24px 0 0 blue)") {
    const std::string style = "style=\"filter: " + std::string(functions) + "\"";
    for (std::size_t at = content.find("$F"); at != std::string::npos; at = content.find("$F")) {
      content.replace(at, 2, style);
    }
    SVGDocument document = makeDocument(content, Vector2i(64, 64));
    std::vector<std::optional<Box2d>> result;
    ON_CALL(renderer, pushFilterLayer(_, _))
        .WillByDefault([&](const components::FilterGraph& graph, const std::optional<Box2d>&) {
          result.push_back(graph.contentBounds);
        });
    driver.draw(document);
    return result;
  }
};

TEST_F(RendererDriverFilterInputTest, ShapeInItsOwnUserSpace) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(<g transform="translate(-50 0)">
                <rect x="30" y="24" width="16" height="16" $F/></g>)svg"),
              ElementsAre(Optional(BoxEq(Vector2d(30, 24), Vector2d(46, 40)))));
}

TEST_F(RendererDriverFilterInputTest, GroupHoldsItsChildrenWithTheirClips) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(
                <clipPath id="c"><rect x="-30" width="40" height="10"/></clipPath>
                <g $F><rect x="-200" width="400" height="400" clip-path="url(#c)"/>
                  <rect x="20" y="20" width="10" height="10"/></g>)svg"),
              ElementsAre(Optional(BoxEq(Vector2d(-30, 0), Vector2d(30, 30)))));
}

TEST_F(RendererDriverFilterInputTest, OwnClipPathAppliesAfterTheFilter) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(
                <clipPath id="c"><rect width="64" height="64"/></clipPath>
                <rect x="-20" y="24" width="16" height="16" clip-path="url(#c)" $F/>)svg"),
              ElementsAre(Optional(BoxEq(Vector2d(-20, 24), Vector2d(-4, 40)))));
}

TEST_F(RendererDriverFilterInputTest, GroupThatDrawsNothing) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(<g $F><rect x="-20" width="16" height="16"
                                             visibility="hidden"/></g>)svg"),
              ElementsAre(Optional(BoxEq(Vector2d(), Vector2d()))));
}

TEST_F(RendererDriverFilterInputTest, FilterRegionBoundsADescendant) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(
                <filter id="f" filterUnits="userSpaceOnUse" x="-50" y="0" width="60" height="20">
                  <feFlood flood-color="red"/></filter>
                <g $F><rect width="1" height="1" filter="url(#f)"/></g>)svg"),
              ElementsAre(Optional(BoxEq(Vector2d(-50, 0), Vector2d(10, 20))), Eq(std::nullopt)));
}

TEST_F(RendererDriverFilterInputTest, FunctionOnADescendantHasNoBounds) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(
      contentBounds(R"svg(<g $F><rect x="-20" y="24" width="16" height="16" $F/></g>)svg"),
      ElementsAre(Optional(IsUnbounded()), Optional(BoxEq(Vector2d(-20, 24), Vector2d(-4, 40)))));
}

TEST_F(RendererDriverFilterInputTest, MarkersHaveNoBounds) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(
                <marker id="m" markerWidth="16" markerHeight="16"><rect width="9" height="9"/></marker>
                <path d="M10 10 H20" marker-start="url(#m)" $F/>)svg"),
              ElementsAre(Optional(IsUnbounded())));
}

TEST_F(RendererDriverFilterInputTest, TextThatPaintsAwayFromItsGlyphsHasNoBounds) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // The first layer is the one of the filter function. A text shadow can open more.
  const auto textBounds = [this](std::string_view content) {
    const std::vector<std::optional<Box2d>> bounds = contentBounds(std::string(content));
    return bounds.empty() ? std::nullopt : bounds.front();
  };
  for (const std::string_view text : {
           R"svg(<text y="20" $F>X</text>)svg",
           R"svg(<g text-decoration="underline"><text y="20" $F>X</text></g>)svg",
           R"svg(<g style="text-underline-offset: 90px"><text y="20" $F>X</text></g>)svg",
       }) {
    SCOPED_TRACE(text);
    EXPECT_THAT(textBounds(text), Optional(testing::Not(IsUnbounded())));
  }
  for (const std::string_view text : {
           R"svg(<g $F><text y="20" style="text-shadow: 90px 0 blue">X</text></g>)svg",
           R"svg(<g $F><text y="20">X
                   <tspan style="text-shadow: 90px 0 blue">X</tspan></text></g>)svg",
           R"svg(<style>text::first-line { text-shadow: 90px 0 blue }</style>
                 <text y="20" $F>X</text>)svg",
           R"svg(<g $F><text y="20" style="text-emphasis: filled dot">X</text></g>)svg",
           R"svg(<g style="text-decoration: underline; text-underline-offset: 90px">
                   <text y="20" $F>X</text></g>)svg",
           R"svg(<g style="text-decoration: underline; text-underline-offset: 90px">
                   <g style="text-underline-offset: auto"><text y="20" $F>X</text></g></g>)svg",
           R"svg(<g style="text-decoration: underline; text-underline-position: under">
                   <text y="20" $F>X</text></g>)svg",
           R"svg(<g style="text-decoration: underline 90px"><text y="20" $F>X</text></g>)svg",
       }) {
    SCOPED_TRACE(text);
    EXPECT_THAT(textBounds(text), Optional(IsUnbounded()));
  }
}

TEST_F(RendererDriverFilterInputTest, ReferenceBetweenFunctionsBoundsTheLaterOnes) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  // The layer of the last function opens first.
  EXPECT_THAT(contentBounds(R"svg(
                <filter id="f" filterUnits="userSpaceOnUse" x="-90" y="0" width="100" height="50">
                  <feOffset dy="4"/></filter>
                <rect x="-36" y="20" width="16" height="16" $F/>)svg",
                            "drop-shadow(20px 0 0 blue) url(#f) blur(2px)"),
              ElementsAre(Optional(BoxEq(Vector2d(-90, 0), Vector2d(10, 50))), Eq(std::nullopt),
                          Optional(BoxEq(Vector2d(-36, 20), Vector2d(-20, 36)))));
}

TEST_F(RendererDriverFilterInputTest, ColorFunctionsAreNotMeasured) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  EXPECT_THAT(contentBounds(R"svg(<rect x="-20" y="24" width="16" height="16" $F/>)svg",
                            "grayscale(1) opacity(0.5)"),
              ElementsAre(Eq(std::nullopt)));
}

}  // namespace
}  // namespace donner::svg
