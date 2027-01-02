#include "donner/svg/SVGAnimationElement.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <format>
#include <limits>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVGAnimateElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGMPathElement.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PropertyRegistry.h"

using testing::ElementsAre;
using testing::ElementsAreArray;
using testing::Eq;
using testing::IsSupersetOf;
using testing::Ne;
using testing::Optional;
using testing::StrEq;

namespace donner::svg {
namespace {

/// Parses \p content as the children of an `<svg>` element.
SVGDocument ParseContent(std::string_view content,
                         ProcessingMode mode = ProcessingMode::DynamicInteractive) {
  ParseWarningSink warnings;
  SVGDocument::Settings settings;
  settings.processingMode = mode;
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)" +
          std::string(content) + "</svg>",
      warnings, {}, std::move(settings));
  EXPECT_THAT(parsed, NoParseError());
  return std::move(parsed.result());
}

SVGAnimationElement AnimationById(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value().cast<SVGAnimationElement>();
}

/// Parses a `<set id="a">` on a rect with the given timing attributes.
SVGDocument ParseTiming(std::string_view timing) {
  return ParseContent(R"(<rect><set id="a" attributeName="fill" to="red" )" + std::string(timing) +
                      "/></rect>");
}

std::optional<std::string> TargetId(const SVGAnimationElement& animation) {
  const std::optional<SVGElement> target = animation.targetElement();
  return target ? std::optional<std::string>(target->id().str()) : std::nullopt;
}

/// The `transform` that motion animations apply to `#r` one second into the document.
std::optional<std::string> MotionAtOneSecond(SVGDocument& document) {
  components::AnimationSystem().advance(document.registry(), 1.0);
  const Entity target = document.querySelector("#r").value().entityHandle().entity();
  const auto* values = document.registry().try_get<components::AnimatedValuesComponent>(target);
  if (values == nullptr || !values->overrides.contains("transform")) {
    return std::nullopt;
  }
  return values->overrides.at("transform");
}

/// One end of an interval.
struct Boundary {
  SVGAnimationEvent::Type type;
  double time;

  bool operator==(const Boundary&) const = default;

  friend void PrintTo(const Boundary& boundary, std::ostream* os) {
    *os << (boundary.type == SVGAnimationEvent::Type::Begin ? "Begin(" : "End(") << boundary.time
        << ")";
  }
};

Boundary Begin(double time) {
  return {SVGAnimationEvent::Type::Begin, time};
}

Boundary End(double time) {
  return {SVGAnimationEvent::Type::End, time};
}

/// The begins and ends of all animations of \p document up to 100 seconds, in time order.
std::vector<Boundary> Boundaries(SVGDocument& document) {
  std::vector<Boundary> result;
  for (const SVGAnimationEvent& event : document.animationEvents(-1, 100).events) {
    if (event.type != SVGAnimationEvent::Type::Repeat) {
      result.push_back({event.type, event.time});
    }
  }
  return result;
}

/// The animated attributes of `#r` at \p time: `x` as "a", `y` as "b" and `width` as "c".
std::string ActiveAt(SVGDocument& document, double time) {
  components::AnimationSystem().advance(document.registry(), time);
  const Entity target = document.querySelector("#r").value().entityHandle().entity();
  const auto* values = document.registry().try_get<components::AnimatedValuesComponent>(target);
  std::string result;
  for (const auto& [name, letter] :
       {std::pair("x", 'a'), std::pair("y", 'b'), std::pair("width", 'c')}) {
    if (values != nullptr &&
        (values->overrides.contains(name) || values->contextualLengths.contains(name))) {
      result += letter;
    }
  }
  return result.empty() ? "-" : result;
}

/// Each change of \ref ActiveAt in the first 13 seconds, for animations that change at multiples of
/// 0.25 seconds. For example, "0:a 1:b" if `x` is animated for a second and `y` from then on.
std::string Activity(SVGDocument& document) {
  std::ostringstream result;
  std::string last;
  for (double time = 0; time < 13; time += 0.25) {
    const std::string active = ActiveAt(document, time + 0.125);
    if (active != last) {
      result << (last.empty() ? "" : " ") << time << ":" << active;
      last = active;
    }
  }
  return result.str();
}

/// Parses `#r` with a `<set>` with the given timing for each of `x`, `y` and `width`, with the ids
/// `a`, `b` and `c`. An empty timing leaves the animation out. \p others follows them in `#r`.
SVGDocument ParseCycle(std::string_view a, std::string_view b = "", std::string_view c = "",
                       std::string_view others = "") {
  std::string content = R"(<rect id="r">)";
  for (const auto& [id, name, timing] :
       {std::tuple("a", "x", a), std::tuple("b", "y", b), std::tuple("c", "width", c)}) {
    if (!timing.empty()) {
      content += std::string("<set id='") + id + "' attributeName='" + name + "' to='1' " +
                 std::string(timing) + "/>";
    }
  }
  return ParseContent(content + std::string(others) + "</rect>");
}

/// The first \p count frame times after 0, each asked for at the one before it.
std::vector<double> NextFrameTimes(SVGDocument& document, int count) {
  std::vector<double> times;
  for (int i = 0; i < count; ++i) {
    document.setTime(times.empty() ? 0 : times.back());
    const auto next = components::AnimationSystem().nextAnimationFrameTime(document.registry());
    if (!next) {
      break;
    }
    times.push_back(*next);
  }
  return times;
}

}  // namespace

/// @test The four timed animation elements cast to the base class, and `<mpath>` does not.
TEST(SVGAnimationElementTests, IsBaseOfTimedAnimationElements) {
  auto document = ParseContent(R"(
    <rect id="r">
      <animate/><set/><animateTransform/>
      <animateMotion><mpath id="path"/></animateMotion>
    </rect>)");
  for (const std::string_view selector : {"animate", "set", "animateTransform", "animateMotion"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(document.querySelector(selector)->tryCast<SVGAnimationElement>(), Ne(std::nullopt));
  }
  EXPECT_THAT(document.querySelector("#path")->tryCast<SVGAnimationElement>(), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#r")->tryCast<SVGAnimationElement>(), Eq(std::nullopt));
}

/// @test The target is the `href` element, then the `xlink:href` element, then the parent.
TEST(SVGAnimationElementTests, TargetElementIsReferenceOrParent) {
  auto document = ParseContent(R"(
    <rect id="other"/><rect id="legacy"/>
    <rect id="parent">
      <animate id="byParent"/>
      <set id="byHref" href="#other"/>
      <animateTransform id="byXlink" xlink:href="#legacy"/>
      <animateMotion id="byBoth" href="#other" xlink:href="#legacy"/>
      <set id="missing" href="#nothing"/>
      <set id="empty" href=""/>
    </rect>)");
  EXPECT_THAT(TargetId(AnimationById(document, "#byParent")), Optional(StrEq("parent")));
  EXPECT_THAT(TargetId(AnimationById(document, "#byHref")), Optional(StrEq("other")));
  EXPECT_THAT(TargetId(AnimationById(document, "#byXlink")), Optional(StrEq("legacy")));
  EXPECT_THAT(TargetId(AnimationById(document, "#byBoth")), Optional(StrEq("other")));
  EXPECT_THAT(TargetId(AnimationById(document, "#missing")), Eq(std::nullopt));
  EXPECT_THAT(TargetId(AnimationById(document, "#empty")), Eq(std::nullopt));
}

/// @test The target is the element that the `href` names by a fragment of the same document. Any
/// other value has no target, not even the parent.
TEST(SVGAnimationElementTests, TargetElementIsNamedByAFragment) {
  const std::vector<std::pair<std::string_view, std::optional<std::string>>> cases = {
      {"#b", "b"},
      {" #b ", "b"},
      {"#%62", "b"},
      {"#a%20b", "a b"},
      {"b", std::nullopt},
      {"%62", std::nullopt},
      {"other.svg", std::nullopt},
      {"other.svg#b", std::nullopt},
      {"#", std::nullopt},
      {" ", std::nullopt},
      {"", std::nullopt},
      {"#missing", std::nullopt},
  };
  for (const std::string_view element : {"animate", "set", "animateTransform", "animateMotion"}) {
    for (const std::string_view attribute : {"href", "xlink:href"}) {
      for (const auto& [href, target] : cases) {
        SCOPED_TRACE(testing::Message() << element << " " << attribute << "=\"" << href << "\"");
        auto document =
            ParseContent(R"(<rect id="b"/><rect id="a b"/><rect id="parent"><)" +
                         std::string(element) + R"( id="animation" )" + std::string(attribute) +
                         "=\"" + std::string(href) + "\"/></rect>");
        EXPECT_THAT(TargetId(AnimationById(document, "#animation")), Eq(target));
      }
    }
  }
}

/// @test The target follows edits to the attribute and the tree.
TEST(SVGAnimationElementTests, TargetElementFollowsMutations) {
  auto document = ParseContent(R"(
    <rect id="other"/><rect id="parent"><set id="a" attributeName="fill" to="red"/></rect>)");
  SVGAnimationElement animation = AnimationById(document, "#a");

  animation.setAttribute("href", "#other");
  EXPECT_THAT(TargetId(animation), Optional(StrEq("other")));
  document.querySelector("#other")->remove();
  EXPECT_THAT(TargetId(animation), Eq(std::nullopt));
  animation.removeAttribute("href");
  EXPECT_THAT(TargetId(animation), Optional(StrEq("parent")));
  document.querySelector("#parent")->remove();
  EXPECT_THAT(TargetId(animation), Eq(std::nullopt));
}

/// @test Only the element that `href` names has an animated value, also after an edit, and an
/// element that gets the id later is found.
TEST(SVGAnimationElementTests, AnimatedValueFollowsHref) {
  auto document = ParseContent(R"(
    <rect id="b"/><rect class="later"/>
    <rect id="parent"><set id="a" href="b" attributeName="fill" to="red"/></rect>)");
  const auto animated = [&document] {
    components::AnimationSystem().advance(document.registry(), 1.0);
    std::vector<std::string> result;
    for (const std::string selector : {"#b", ".later", "#parent"}) {
      const Entity entity = document.querySelector(selector).value().entityHandle().entity();
      const auto* values = document.registry().try_get<components::AnimatedValuesComponent>(entity);
      if (values != nullptr &&
          (values->overrides.contains("fill") || values->contextualLengths.contains("fill"))) {
        result.push_back(selector);
      }
    }
    return result;
  };
  SVGAnimationElement animation = AnimationById(document, "#a");

  EXPECT_THAT(animated(), testing::IsEmpty());
  animation.setAttribute("href", "#b");
  EXPECT_THAT(animated(), ElementsAre("#b"));
  animation.setAttribute("href", "b");
  EXPECT_THAT(animated(), testing::IsEmpty());

  animation.setAttribute("href", "#c");
  EXPECT_THAT(animated(), testing::IsEmpty());
  document.querySelector(".later")->setAttribute("id", "c");
  EXPECT_THAT(animated(), ElementsAre(".later"));
}

/// @test The start time is that of the active interval, or else of the next one, at any time.
TEST(SVGAnimationElementTests, GetStartTimeReportsCurrentInterval) {
  struct Case {
    std::string_view timing;
    /// Document times, in the order they are set, with the expected start time at each.
    std::vector<std::pair<double, std::optional<double>>> samples;
  };
  const std::vector<Case> cases = {
      {R"(dur="1s")", {{0, 0}, {0.5, 0}, {1, std::nullopt}}},
      {R"(begin="2s" dur="3s")",
       {{0, 2}, {2, 2}, {4.5, 2}, {5, std::nullopt}, {9, std::nullopt}, {1, 2}}},
      {R"(begin="2s" dur="3s" fill="freeze")", {{4.5, 2}, {5, std::nullopt}}},
      {R"(begin="1s; 3s" dur="1s")",
       {{0, 1}, {1, 1}, {1.5, 1}, {2, 3}, {3, 3}, {4, std::nullopt}, {1.5, 1}}},
      {R"(begin="1s" dur="1s" repeatCount="3")", {{0, 1}, {3.5, 1}, {4, std::nullopt}}},
      {R"(begin="1s" dur="1s" repeatCount="indefinite")", {{0, 1}, {1000, 1}}},
      {R"(begin="1s" dur="indefinite")", {{0, 1}, {1000, 1}}},
      {R"(begin="1s")", {{0, 1}, {1000, 1}}},
      {R"(begin="1s" dur="10s" end="4s")", {{3.5, 1}, {4, std::nullopt}}},
      {R"(begin="5s" dur="4s" end="2s")",
       {{0, std::nullopt}, {5, std::nullopt}, {6, std::nullopt}}},
      {R"(begin="0s; 3s" dur="5s")", {{1, 0}, {3, 3}, {7.5, 3}, {8, std::nullopt}}},
      {R"(begin="0s; 3s; 6s" dur="5s" restart="whenNotActive")",
       {{3, 0}, {5, 6}, {11, std::nullopt}}},
      {R"(begin="0s; 6s" dur="5s" restart="never")", {{3, 0}, {5, std::nullopt}}},
      {R"(begin="-1s" dur="3s")", {{0, -1}, {1.5, -1}, {2, std::nullopt}}},
      {R"(begin="-5s" dur="2s")", {{0, std::nullopt}}},
      {R"(begin="indefinite" dur="1s")", {{0, std::nullopt}, {5, std::nullopt}}},
      {R"(begin="missing.begin" dur="1s")", {{0, std::nullopt}}},
  };
  for (const Case& test : cases) {
    SCOPED_TRACE(test.timing);
    auto document = ParseTiming(test.timing);
    const SVGAnimationElement animation = AnimationById(document, "#a");
    std::vector<std::pair<double, std::optional<double>>> actual;
    for (const auto& [time, expected] : test.samples) {
      document.setTime(time);
      const Expected<double, DomError> start = animation.getStartTime();
      actual.emplace_back(animation.getCurrentTime(), start ? std::optional(*start) : std::nullopt);
    }
    EXPECT_THAT(actual, ElementsAreArray(test.samples));
  }
}

/// @test Start times that depend on another animation or on an event resolve like rendering does.
TEST(SVGAnimationElementTests, GetStartTimeResolvesSyncbaseAndEventTimes) {
  auto document = ParseContent(R"(
    <rect id="r">
      <set id="first" attributeName="fill" to="red" begin="r.click" dur="2s"/>
      <set id="second" attributeName="fill" to="blue" begin="first.end+1s" dur="2s"/>
    </rect>)");
  const SVGAnimationElement first = AnimationById(document, "#first");
  const SVGAnimationElement second = AnimationById(document, "#second");
  EXPECT_THAT(first.getStartTime(), IsDomError(DomErrorType::InvalidStateError));
  EXPECT_THAT(second.getStartTime(), IsDomError(DomErrorType::InvalidStateError));

  document.setTime(4);
  ASSERT_THAT(document.dispatchAnimationEvent("click", *document.querySelector("#r")), Eq(true));
  EXPECT_THAT(first.getStartTime(), Optional(4.0));
  EXPECT_THAT(second.getStartTime(), Optional(7.0));
}

/// @test Timing queries reflect attribute edits without a render in between.
TEST(SVGAnimationElementTests, TimingFollowsAttributeEdits) {
  auto document = ParseTiming(R"(begin="2s" dur="3s")");
  SVGAnimationElement animation = AnimationById(document, "#a");
  EXPECT_THAT(animation.getStartTime(), Optional(2.0));
  EXPECT_THAT(animation.getSimpleDuration(), Optional(3.0));

  animation.setAttribute("begin", "4s");
  animation.setAttribute("dur", "500ms");
  EXPECT_THAT(animation.getStartTime(), Optional(4.0));
  EXPECT_THAT(animation.getSimpleDuration(), Optional(0.5));

  animation.removeAttribute("begin");
  animation.removeAttribute("dur");
  EXPECT_THAT(animation.getStartTime(), Optional(0.0));
  EXPECT_THAT(animation.getSimpleDuration(), IsDomError(DomErrorType::NotSupportedError));
}

/// @test An element outside the document has no current interval but keeps its simple duration.
TEST(SVGAnimationElementTests, DetachedElementHasNoInterval) {
  auto document = ParseTiming(R"(dur="3s")");
  SVGAnimationElement animation = AnimationById(document, "#a");
  animation.remove();
  EXPECT_THAT(animation.getStartTime(), IsDomError(DomErrorType::InvalidStateError));
  EXPECT_THAT(animation.getSimpleDuration(), Optional(3.0));
  EXPECT_THAT(animation.beginElement(), Eq(false));

  SVGAnimateElement created = SVGAnimateElement::Create(document);
  EXPECT_THAT(created.targetElement(), Eq(std::nullopt));
  EXPECT_THAT(created.getStartTime(), IsDomError(DomErrorType::InvalidStateError));
  EXPECT_THAT(created.getSimpleDuration(), IsDomError(DomErrorType::NotSupportedError));
  created.setAttribute("dur", "2s");
  EXPECT_THAT(created.getSimpleDuration(), Optional(2.0));
}

/// @test Reading the timing does not change what a later begin, end or sample does.
TEST(SVGAnimationElementTests, QueriesDoNotDisturbTimeline) {
  const auto run = [](bool query) {
    auto document = ParseContent(R"(
      <rect id="r"><animateMotion id="a" path="M0 0H100" begin="indefinite" dur="2s"/></rect>)");
    SVGAnimationElement animation = AnimationById(document, "#a");
    const auto maybeQuery = [&] {
      if (query) {
        (void)animation.targetElement();
        (void)animation.getStartTime();
        (void)animation.getSimpleDuration();
      }
    };
    std::vector<std::optional<std::string>> samples;
    maybeQuery();
    animation.beginElementAt(0.5);
    maybeQuery();
    samples.push_back(MotionAtOneSecond(document));
    document.setTime(1.5);
    maybeQuery();
    animation.endElement();
    maybeQuery();
    samples.push_back(MotionAtOneSecond(document));
    for (const SVGAnimationEvent& event : document.animationEvents(0, 10).events) {
      samples.push_back(std::to_string(event.time));
    }
    return samples;
  };
  const auto expected = run(false);
  EXPECT_THAT(expected,
              ElementsAre(Optional(StrEq("translate(25, 0)")), Optional(StrEq("translate(25, 0)")),
                          Optional(StrEq("0.500000")), Optional(StrEq("1.500000"))));
  EXPECT_THAT(run(true), Eq(expected));
}

/// @test The queries work while the document allows concurrent access.
TEST(SVGAnimationElementTests, QueriesInConcurrentDom) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  auto document = ParseTiming(R"(begin="2s" dur="3s")");
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  const SVGAnimationElement animation = AnimationById(document, "#a");
  document.setTime(1);
  EXPECT_THAT(animation.targetElement(), Ne(std::nullopt));
  EXPECT_THAT(animation.getCurrentTime(), Eq(1.0));
  EXPECT_THAT(animation.getStartTime(), Optional(2.0));
  EXPECT_THAT(animation.getSimpleDuration(), Optional(3.0));
}

/// @test The queries work inside a read scope the caller already holds.
TEST(SVGAnimationElementTests, QueriesInsideReadScope) {
  for (const ThreadingMode mode : {ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom}) {
    if (!kThreadingEnabled && mode == ThreadingMode::ConcurrentDom) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "mode " << static_cast<int>(mode));
    auto document = ParseTiming(R"(begin="2s" dur="3s")");
    document.setThreadingMode(mode);
    const SVGAnimationElement animation = AnimationById(document, "#a");
    document.setTime(1);
    animation.withReadAccess([&](DocumentReadAccess&, EntityHandle) {
      EXPECT_THAT(animation.targetElement(), Ne(std::nullopt));
      EXPECT_THAT(animation.getCurrentTime(), Eq(1.0));
      EXPECT_THAT(animation.getStartTime(), Optional(2.0));
      EXPECT_THAT(animation.getSimpleDuration(), Optional(3.0));
    });
    // The scope gave its access back, so a write still succeeds.
    document.setTime(6);
    EXPECT_THAT(animation.getStartTime(), IsDomError(DomErrorType::InvalidStateError));
  }
}

/// @test Documents with more animations than the limit do not animate, so have no intervals.
TEST(SVGAnimationElementTests, TooManyAnimationsHaveNoInterval) {
  std::string content = R"(<rect><set id="a" dur="3s"/>)";
  for (int i = 0; i < 4096; ++i) {
    content += "<set/>";
  }
  auto document = ParseContent(content + "</rect>");
  const SVGAnimationElement animation = AnimationById(document, "#a");
  EXPECT_THAT(animation.getStartTime(), IsDomError(DomErrorType::InvalidStateError));
  EXPECT_THAT(animation.getSimpleDuration(), Optional(3.0));
}

/// @test Elements outside the SVG namespace are not animated, so are not targets.
TEST(SVGAnimationElementTests, TargetElementMustBeSvg) {
  auto document = ParseContent(R"(
    <foreign id="foreign" xmlns="urn:example">
      <set xmlns="http://www.w3.org/2000/svg" id="child"/>
    </foreign>
    <rect><set id="reference" href="#foreign"/></rect>)");
  EXPECT_THAT(TargetId(AnimationById(document, "#child")), Eq(std::nullopt));
  EXPECT_THAT(TargetId(AnimationById(document, "#reference")), Eq(std::nullopt));
}

/// An animation can run if at most 4096 elements lead from it to the root. Whether its ancestors
/// were asked before makes no difference.
TEST(SVGAnimationElementTests, DepthLimitDoesNotDependOnTheOrder) {
  SVGDocument document;
  SVGElement parent = SVGGElement::Create(document);
  for (int depth = 2; depth <= 4095; ++depth) {
    SVGElement child = SVGGElement::Create(document);
    parent.appendChild(child);
    parent = child;
  }
  SVGElement atLimit = SVGAnimateElement::Create(document);
  parent.appendChild(atLimit);
  SVGElement group = SVGGElement::Create(document);
  parent.appendChild(group);
  SVGElement overLimit = SVGAnimateElement::Create(document);
  group.appendChild(overLimit);

  for (const bool deepestFirst : {false, true}) {
    SCOPED_TRACE(testing::Message() << "deepestFirst=" << deepestFirst);
    components::SvgNamespaceResults results;
    const auto canRun = [&](const SVGElement& animation) {
      return components::CanAnimationRun(document.registry(), animation.entityHandle().entity(),
                                         results);
    };
    if (deepestFirst) {
      EXPECT_THAT(canRun(overLimit), Eq(false));
    }
    EXPECT_THAT(canRun(atLimit), Eq(true));
    EXPECT_THAT(canRun(overLimit), Eq(false));
  }
}

/// @test Secure static documents do not animate, and secure animated ones only run authored times.
TEST(SVGAnimationElementTests, ProcessingModes) {
  constexpr std::string_view kContent =
      R"(<rect><set id="a" attributeName="fill" to="red" begin="2s" dur="3s"/></rect>)";
  auto secureStatic = ParseContent(kContent, ProcessingMode::SecureStatic);
  SVGAnimationElement staticAnimation = AnimationById(secureStatic, "#a");
  EXPECT_THAT(staticAnimation.getStartTime(), IsDomError(DomErrorType::InvalidStateError));
  EXPECT_THAT(staticAnimation.beginElement(), Eq(false));

  auto secureAnimated = ParseContent(kContent, ProcessingMode::SecureAnimated);
  SVGAnimationElement animation = AnimationById(secureAnimated, "#a");
  EXPECT_THAT(animation.getStartTime(), Optional(2.0));
  EXPECT_THAT(animation.beginElement(), Eq(false));
  EXPECT_THAT(animation.getStartTime(), Optional(2.0));
}

/// @test The simple duration is `dur` alone, and is undefined unless it is a positive clock value.
TEST(SVGAnimationElementTests, GetSimpleDuration) {
  const std::vector<std::pair<std::string_view, std::optional<double>>> cases = {
      {R"(dur="3s")", 3},
      {R"(dur="00:01:30.5")", 90.5},
      {R"(dur="3s" repeatCount="4")", 3},
      {R"(dur="3s" repeatCount="indefinite")", 3},
      {R"(dur="3s" repeatDur="1s")", 3},
      {R"(dur="3s" end="1s")", 3},
      {R"(dur="3s" min="5s")", 3},
      {R"(dur="3s" begin="indefinite")", 3},
      {"", std::nullopt},
      {R"(end="2s")", std::nullopt},
      {R"(dur="indefinite")", std::nullopt},
      {R"(dur="media")", std::nullopt},
      {R"(dur="0s")", std::nullopt},
      {R"(dur="-1s")", std::nullopt},
      {R"(dur="soon")", std::nullopt},
  };
  for (const auto& [timing, expected] : cases) {
    SCOPED_TRACE(timing);
    auto document = ParseTiming(timing);
    const SVGAnimationElement animation = AnimationById(document, "#a");
    const testing::Matcher<Expected<double, DomError>> matchesExpected =
        expected ? testing::Matcher<Expected<double, DomError>>(HoldsValue(*expected))
                 : IsDomError(DomErrorType::NotSupportedError);
    EXPECT_THAT(animation.getSimpleDuration(), matchesExpected);
    document.setTime(100);
    EXPECT_THAT(animation.getSimpleDuration(), matchesExpected);
  }
}

/// @test Begin and end calls schedule instances relative to the document time.
TEST(SVGAnimationElementTests, BeginAndEndElement) {
  auto document = ParseTiming(R"(begin="indefinite" dur="10s")");
  SVGAnimationElement animation = AnimationById(document, "#a");

  document.setTime(2);
  EXPECT_THAT(animation.beginElement(), Eq(true));
  EXPECT_THAT(animation.getStartTime(), Optional(2.0));

  document.setTime(3);
  EXPECT_THAT(animation.endElementAt(1.5), Eq(true));
  EXPECT_THAT(animation.getStartTime(), Optional(2.0));
  document.setTime(4.5);
  EXPECT_THAT(animation.getStartTime(), IsDomError(DomErrorType::InvalidStateError));

  EXPECT_THAT(animation.beginElementAt(2), Eq(true));
  EXPECT_THAT(animation.getStartTime(), Optional(6.5));
  document.setTime(7);
  EXPECT_THAT(animation.endElement(), Eq(true));
  EXPECT_THAT(animation.getStartTime(), IsDomError(DomErrorType::InvalidStateError));

  EXPECT_THAT(animation.beginElementAt(std::numeric_limits<double>::quiet_NaN()), Eq(false));

  using Type = SVGAnimationEvent::Type;
  std::vector<std::pair<Type, double>> boundaries;
  for (const SVGAnimationEvent& event : document.animationEvents(0, 100).events) {
    boundaries.emplace_back(event.type, event.time);
  }
  EXPECT_THAT(boundaries, ElementsAre(std::pair(Type::Begin, 2.0), std::pair(Type::End, 4.5),
                                      std::pair(Type::Begin, 6.5), std::pair(Type::End, 7.0)));
}

/// @test An event named in `end` is still ignored while the animation is not active.
TEST(SVGAnimationElementTests, EndEventBeforeTheBeginIsIgnored) {
  auto document = ParseTiming(R"(begin="indefinite" end="click" dur="10s")");
  SVGAnimationElement animation = AnimationById(document, "#a");
  EXPECT_THAT(document.dispatchAnimationEvent("click", *animation.targetElement()), Eq(false));
  EXPECT_THAT(animation.beginElement(), Eq(true));
  document.setTime(3);
  EXPECT_THAT(document.dispatchAnimationEvent("click", *animation.targetElement()), Eq(true));
  EXPECT_THAT(Boundaries(document), ElementsAre(Begin(0), End(3)));
}

/// @test A `dur` of zero or below is ignored, which leaves the simple duration indefinite. The
/// other attributes still limit the active duration.
TEST(SVGAnimationElementTests, DurationNotAboveZeroIsIndefinite) {
  for (const std::string dur : {"0s", "0", "-1s"}) {
    SCOPED_TRACE(dur);
    const auto boundaries = [&](std::string_view limits) {
      auto document = ParseTiming("begin='2s' dur='" + dur + "' " + std::string(limits));
      return Boundaries(document);
    };
    EXPECT_THAT(boundaries(""), ElementsAre(Begin(2)));
    EXPECT_THAT(boundaries("repeatCount='2'"), ElementsAre(Begin(2)));
    EXPECT_THAT(boundaries("repeatDur='3s'"), ElementsAre(Begin(2), End(5)));
    EXPECT_THAT(boundaries("max='3s'"), ElementsAre(Begin(2), End(5)));
    EXPECT_THAT(boundaries("end='4s'"), ElementsAre(Begin(2), End(4)));
  }
}

/// @test There is no interval when every specified end is before the begin, unless an event could
/// still supply a later end.
TEST(SVGAnimationElementTests, NoIntervalWhenEveryEndIsBeforeTheBegin) {
  struct Case {
    std::string_view timing;  // Refers to a string literal.
    std::vector<Boundary> boundaries;
  };
  const std::vector<Case> cases = {
      {R"(begin="5s" end="2s" dur="4s")", {}},
      {R"(end="-1s" dur="4s")", {}},
      {R"(begin="5s" end="2s" dur="4s" min="3s")", {}},
      {R"(begin="5s" end="2s; 7s" dur="4s")", {Begin(5), End(7)}},
      {R"(begin="5s" end="5s" dur="4s")", {Begin(5), End(5)}},
      {R"(begin="0s; 5s" end="2s" dur="4s")", {Begin(0), End(2)}},
      {R"(begin="0s; 5s; 8s" end="2s; 6s" dur="4s")", {Begin(0), End(2), Begin(5), End(6)}},
      // An end that ended the interval before does not end the next one as it begins.
      {R"(begin="0s; 2s" end="2s; 4s" dur="9s")", {Begin(0), End(2), Begin(2), End(4)}},
      {R"(begin="0s; 2s" end="2s" dur="9s")", {Begin(0), End(2)}},
      {R"(begin="0s; 2s" end="2s; indefinite" dur="9s")", {Begin(0), End(2), Begin(2), End(11)}},
      // The second begin ends the first interval, although no interval follows.
      {R"(begin="0s; 3s" end="2s" dur="9s" min="4s")", {Begin(0), End(3)}},
      {R"(begin="0s; 3s" end="2s" dur="9s" min="4s" restart="whenNotActive")", {Begin(0), End(4)}},
      // Ends that are still open.
      {R"(begin="5s" end="2s; indefinite" dur="4s")", {Begin(5), End(9)}},
      {R"(begin="5s" end="2s; click" dur="4s")", {Begin(5), End(9)}},
      {R"x(begin="5s" end="2s; missing.repeat(1)" dur="4s")x", {Begin(5), End(9)}},
      {R"x(begin="5s" end="2s; repeat(2)" dur="4s")x", {Begin(5), End(9)}},
      {R"x(begin="5s" end="2s; accessKey(a)" dur="4s")x", {Begin(5), End(9)}},
      {R"x(begin="5s" end="2s; accessKey(.)+1s" dur="4s")x", {Begin(5), End(9)}},
      {R"(begin="5s" end="2s; missing.end" dur="4s")", {Begin(5), End(9)}},
      {R"(begin="5s" end="missing.end" dur="4s")", {Begin(5), End(9)}},
      {R"(begin="5s" end="" dur="4s")", {Begin(5), End(9)}},
  };
  for (const Case& test : cases) {
    SCOPED_TRACE(test.timing);
    auto document = ParseTiming(test.timing);
    EXPECT_THAT(Boundaries(document), ElementsAreArray(test.boundaries));
  }
}

/// @test Ends that depend on another animation count once that animation has an interval, and an
/// animation without an interval starts nothing that depends on it.
TEST(SVGAnimationElementTests, NoIntervalWithSyncbaseEnds) {
  const auto boundaries = [](std::string_view source, std::string_view end) {
    auto document = ParseContent("<rect id='r'><set id='source' attributeName='x' to='1' " +
                                 std::string(source) + "/><set id='a' attributeName='y' to='1' " +
                                 "begin='5s' dur='4s' end='" + std::string(end) +
                                 "'/><set attributeName='width' to='1' begin='a.begin+20s' "
                                 "dur='1s'/></rect>");
    return Boundaries(document);
  };
  EXPECT_THAT(boundaries("begin='1s' dur='1s'", "source.end"), ElementsAre(Begin(1), End(2)));
  EXPECT_THAT(boundaries("begin='1s' dur='6s'", "source.end"),
              ElementsAre(Begin(1), Begin(5), End(7), End(7), Begin(25), End(26)));
  EXPECT_THAT(boundaries("begin='1s'", "2s; source.end"),
              ElementsAre(Begin(1), Begin(5), End(9), Begin(25), End(26)))
      << "The end of an animation that does not end is not resolved";
  EXPECT_THAT(boundaries("begin='indefinite'", "2s; source.begin"), testing::IsEmpty());
}

/// @test The first interval must end after the document begins, or begin and end as it begins.
/// See https://www.w3.org/TR/SMIL3/smil-timing.html#Timing-BeginEnd-LC-Start
TEST(SVGAnimationElementTests, IntervalsBeforeTheDocumentBeginsAreSkipped) {
  struct Case {
    std::string_view a;  // The timings and the activity refer to string literals.
    std::string_view b;
    std::string_view activity;
    std::optional<double> start;  ///< The start time of `a` at 0.5 seconds.
  };
  const std::vector<Case> cases = {
      {R"(begin="-5s" dur="2s" fill="freeze")", "", "0:-", std::nullopt},
      {R"(begin="-5s" dur="2s" repeatCount="2" fill="freeze")", "", "0:-", std::nullopt},
      {R"(begin="-5s" end="-3s" fill="freeze")", "", "0:-", std::nullopt},
      {R"(begin="-2s" dur="2s" fill="freeze")", "", "0:-", std::nullopt},
      {R"(begin="-2s" end="0s" fill="freeze")", "", "0:-", std::nullopt},
      {R"(begin="-5s; 3s" dur="2s" fill="freeze")", "", "0:- 3:a", 3},
      {R"(begin="-5s; 3s" dur="2s" restart="never")", "", "0:- 3:a 5:-", 3},
      {R"(begin="-5s" dur="2s")", R"(begin="a.end+4s" dur="1s")", "0:-", std::nullopt},
      {R"(begin="-5s; 3s" dur="2s")", R"(begin="a.end+4s" dur="1s")", "0:- 3:a 5:- 9:b 10:-", 3},
      // An interval that reaches past the document begin.
      {R"(begin="-5s" dur="2s" repeatCount="3" fill="freeze")", "", "0:a", -5},
      {R"(begin="-5s" dur="2s" min="6s" fill="freeze")", "", "0:a", -5},
      {R"(begin="-5s; -1s" dur="2s")", "", "0:a 1:-", -1},
      {R"(begin="0s" end="0s" fill="freeze")", "", "0:a", std::nullopt},
      // Only the first interval must reach past it. The next begin can end that one earlier.
      {R"(begin="-5s; -4s" dur="7s" restart="always")", "", "0:a 3:-", -4},
      {R"(begin="-5s; -4s; 6s" end="-3s; 8s" dur="7s")", "", "0:- 6:a 8:-", 6},
      // The begin of `b` cuts its first interval short before the end of `a` moves to 0.
      {R"(begin="-0.5s; 0s" dur="4s")",
       R"(begin="-1.5s; a.begin-0.25s" end="a.end; -2.25s" dur="2s" fill="freeze")", "0:a 4:-", 0},
  };
  for (const Case& test : cases) {
    SCOPED_TRACE(std::string(test.a) + " " + std::string(test.b));
    auto document = ParseCycle(test.a, test.b);
    EXPECT_THAT(Activity(document), StrEq(test.activity));
    EXPECT_THAT(Activity(document), StrEq(test.activity)) << "After seeking back to the start";
    document.setTime(0.5);
    const testing::Matcher<Expected<double, DomError>> matchesStart =
        test.start ? testing::Matcher<Expected<double, DomError>>(HoldsValue(*test.start))
                   : IsDomError(DomErrorType::InvalidStateError);
    EXPECT_THAT(AnimationById(document, "#a").getStartTime(), matchesStart);
  }
}

/// @test A cycle whose first animation is over before the document begins starts with its next
/// begin.
TEST(SVGAnimationElementTests, TimingCycleSkipsIntervalsBeforeTheDocumentBegins) {
  constexpr std::string_view kNext = R"(begin="a.end" dur="1s")";
  auto over = ParseCycle(R"(begin="-5s; b.end" dur="1s")", kNext);
  EXPECT_THAT(Activity(over), StrEq("0:-"));
  auto later = ParseCycle(R"(begin="-5s; 9s; b.end" dur="1s")", kNext);
  EXPECT_THAT(Activity(later), StrEq("0:- 9:a 10:b 11:a 12:b"));
}

/// @test `beginElementAt` with a time in the past. The interval counts if it ends after the
/// document begins.
TEST(SVGAnimationElementTests, BeginElementInThePast) {
  constexpr std::string_view kTiming = R"(begin="indefinite" dur="2s" fill="freeze")";
  auto beforeDocument = ParseCycle(kTiming);
  EXPECT_THAT(AnimationById(beforeDocument, "#a").beginElementAt(-5), Eq(true));
  EXPECT_THAT(Activity(beforeDocument), StrEq("0:-"));

  auto document = ParseTiming(kTiming);
  document.setTime(10);
  EXPECT_THAT(AnimationById(document, "#a").beginElementAt(-5), Eq(true));
  EXPECT_THAT(Boundaries(document), ElementsAre(Begin(5), End(7)));
}

/// @test `endElementAt` can supply the missing end.
TEST(SVGAnimationElementTests, EndElementSuppliesAMissingEnd) {
  auto document = ParseTiming(R"(begin="5s" end="2s" dur="4s")");
  EXPECT_THAT(AnimationById(document, "#a").endElementAt(7), Eq(true));
  EXPECT_THAT(Boundaries(document), ElementsAre(Begin(5), End(7)));
}

/// @test An "indefinite" begin takes none of the places for times added at runtime, so a full list
/// does not stop the other animations.
TEST(SVGAnimationElementTests, IndefiniteBeginLeavesRoomForRuntimeBegins) {
  auto document = ParseContent(R"(<rect>
      <set id="a" attributeName="fill" to="red" begin="indefinite" dur="1s"/>
      <set attributeName="x" to="1" begin="1s" dur="1s"/></rect>)");
  SVGAnimationElement animation = AnimationById(document, "#a");
  for (int i = 0; i < 1024; ++i) {
    ASSERT_THAT(animation.beginElementAt(200 + i), Eq(true)) << i;
  }
  EXPECT_THAT(Boundaries(document), ElementsAre(Begin(1), End(2)));
}

/// @test An "indefinite" end takes none of the places for times added at runtime.
TEST(SVGAnimationElementTests, IndefiniteEndLeavesRoomForRuntimeEnds) {
  auto document = ParseTiming(R"(begin="5s" end="indefinite" dur="4s")");
  SVGAnimationElement animation = AnimationById(document, "#a");
  for (int i = 0; i < 1024; ++i) {
    ASSERT_THAT(animation.endElementAt(200 + i), Eq(true)) << i;
  }
  EXPECT_THAT(Boundaries(document), ElementsAre(Begin(5), End(9)));
}

/// @test Animations that keep undoing each other's interval settle, and the other animations run.
/// In these cases the result does not depend on how many others there are.
TEST(SVGAnimationElementTests, ContradictoryTimingCycleLeavesOthersRunning) {
  struct Case {
    std::string_view name;   // Refers to a string literal.
    std::string_view cycle;  // Refers to a string literal.
    std::vector<Boundary> boundaries;
  };
  const std::vector<Case> cases = {
      {"one interval",
       R"(<set id="a" attributeName="x" to="1" begin="5s" end="b.begin" dur="4s"/>
          <set id="b" attributeName="y" to="1" begin="a.begin-3s" dur="1s"/>)",
       {Begin(2), End(3)}},
      {"one interval, reverse order",
       R"(<set id="b" attributeName="y" to="1" begin="a.begin-3s" dur="1s"/>
          <set id="a" attributeName="x" to="1" begin="5s" end="b.begin" dur="4s"/>)",
       {Begin(2), End(3)}},
      {"two intervals",
       R"(<set id="a" attributeName="x" to="1" begin="0s; 5s" end="b.begin" dur="4s"/>
          <set id="b" attributeName="y" to="1" begin="a.begin-3s" dur="1s"/>)",
       {Begin(0), End(2), Begin(2), End(3)}},
      {"ring",
       R"(<set id="a" attributeName="x" to="1" begin="5s" end="b.begin-3s" dur="1s"/>
          <set id="b" attributeName="y" to="1" begin="5s" end="c.begin-3s" dur="2s"/>
          <set id="c" attributeName="height" to="1" begin="5s" end="a.begin-3s" dur="3s"/>)",
       {Begin(5), End(7)}},
  };
  for (const Case& test : cases) {
    for (const int others : {1, 2, 3, 4}) {
      SCOPED_TRACE(std::string(test.name) + ", others: " + std::to_string(others));
      std::string content = "<rect>" + std::string(test.cycle);
      std::vector<Boundary> expected = test.boundaries;
      for (int i = 0; i < others; ++i) {
        const int begin = 10 * (i + 1);
        content +=
            "<set attributeName='width' to='1' dur='1s' begin='" + std::to_string(begin) + "s'/>";
        expected.push_back(Begin(begin));
        expected.push_back(End(begin + 1));
      }
      auto document = ParseContent(content + "</rect>");
      EXPECT_THAT(Boundaries(document), ElementsAreArray(expected));
    }
  }

  // Each change of `a` moves its own end half a second later. How the two settle is not specified.
  std::string content = R"(<rect>
      <set id="a" attributeName="x" to="1" begin="b.begin" end="a.end+0.5s"/>
      <set id="b" attributeName="y" to="1" begin="0.75s; 1.75s" end="a.end-1s" dur="2s"/>)";
  std::vector<Boundary> expected;
  for (const int begin : {10, 20, 30, 40}) {
    SCOPED_TRACE(begin);
    content +=
        "<set attributeName='width' to='1' dur='1s' begin='" + std::to_string(begin) + "s'/>";
    expected.push_back(Begin(begin));
    expected.push_back(End(begin + 1));
    auto document = ParseContent(content + "</rect>");
    EXPECT_THAT(Boundaries(document), IsSupersetOf(expected));
  }
}

/// @test Without a cycle, an interval that comes and goes while the timeline is resolved reaches
/// every dependent, however long the chain is.
TEST(SVGAnimationElementTests, AlternatingTimingChainSettles) {
  // Each animation runs only if the one after it does not. They are resolved in document order, so
  // each of them changes once for every animation after it.
  constexpr int kLength = 40;
  std::string content = "<rect>";
  for (int i = 0; i < kLength; ++i) {
    const std::string next = "a" + std::to_string(i + 1);
    content += "<set id='a" + std::to_string(i) + "' attributeName='x' to='1' begin='" +
               std::to_string(i) + "s' dur='1s'" +
               (i + 1 < kLength ? " end='" + next + ".begin-50s'" : "") + "/>";
  }
  auto document = ParseContent(content + "</rect>");
  std::vector<Boundary> expected;
  for (int i = 1; i < kLength; i += 2) {
    expected.push_back(Begin(i));
    expected.push_back(End(i + 1));
  }
  EXPECT_THAT(Boundaries(document), ElementsAreArray(expected));
}

/// @test A value of zero or below is ignored for each attribute that sets a duration, except that a
/// `min` of zero has no effect anyway.
TEST(SVGAnimationElementTests, DurationAttributesNotAboveZeroAreIgnored) {
  const std::vector<std::pair<std::string_view, std::vector<Boundary>>> cases = {
      {R"(dur="4s" repeatDur="0s")", {Begin(1), End(5)}},
      {R"(dur="4s" repeatDur="-1s")", {Begin(1), End(5)}},
      {R"(dur="2s" repeatDur="0s" repeatCount="2")", {Begin(1), End(5)}},
      {R"(repeatDur="0s")", {Begin(1)}},
      {R"(dur="4s" repeatCount="0")", {Begin(1), End(5)}},
      {R"(dur="4s" repeatCount="-1")", {Begin(1), End(5)}},
      {R"(dur="2s" repeatCount="0" repeatDur="5s")", {Begin(1), End(6)}},
      {R"(dur="4s" max="0s")", {Begin(1), End(5)}},
      {R"(dur="4s" max="-1s")", {Begin(1), End(5)}},
      {R"(dur="1s" min="3s" max="0s")", {Begin(1), End(4)}},
      {R"(dur="1s" min="3s" max="-1s")", {Begin(1), End(4)}},
      {R"(dur="2s" min="0s")", {Begin(1), End(3)}},
      {R"(dur="2s" min="-1s")", {Begin(1), End(3)}},
      {R"(dur="0s")", {Begin(1)}},
      {R"(dur="-1s")", {Begin(1)}},
  };
  for (const auto& [timing, boundaries] : cases) {
    SCOPED_TRACE(timing);
    auto document = ParseTiming(R"(begin="1s" )" + std::string(timing));
    EXPECT_THAT(Boundaries(document), ElementsAreArray(boundaries));
  }
}

/// @test Animations that start each other in turn repeat.
/// See https://www.w3.org/TR/SMIL3/smil-timing.html#Timing-BeginEnd-Cycles
TEST(SVGAnimationElementTests, TimingCycleRepeats) {
  struct Case {
    std::string_view name;  // This and the timings refer to string literals.
    std::string_view a;
    std::string_view b;
    std::string_view c;
    std::string_view activity;
  };
  const std::vector<Case> cases = {
      {"itself, by its end", R"(begin="0s; a.end+1s" dur="1s")", "", "",
       "0:a 1:- 2:a 3:- 4:a 5:- 6:a 7:- 8:a 9:- 10:a 11:- 12:a"},
      {"itself, by its begin", R"(begin="0s; a.begin+2s" dur="1s")", "", "",
       "0:a 1:- 2:a 3:- 4:a 5:- 6:a 7:- 8:a 9:- 10:a 11:- 12:a"},
      {"itself, without a gap", R"(begin="0s; a.end" dur="1s")", "", "", "0:a"},
      {"two", R"(begin="0s; b.end" dur="1s")", R"(begin="a.end" dur="1s")", "",
       "0:a 1:b 2:a 3:b 4:a 5:b 6:a 7:b 8:a 9:b 10:a 11:b 12:a"},
      {"two, starting with the second", R"(begin="b.end" dur="1s")",
       R"(begin="0s; a.end" dur="1s")", "",
       "0:b 1:a 2:b 3:a 4:b 5:a 6:b 7:a 8:b 9:a 10:b 11:a 12:b"},
      {"three", R"(begin="0s; c.end" dur="1s")", R"(begin="a.end" dur="1s")",
       R"(begin="b.end" dur="1s")", "0:a 1:b 2:c 3:a 4:b 5:c 6:a 7:b 8:c 9:a 10:b 11:c 12:a"},
      {"offsets", R"(begin="1s; b.end+0.5s" dur="1s")", R"(begin="a.end+0.5s" dur="1s")", "",
       "0:- 1:a 2:- 2.5:b 3.5:- 4:a 5:- 5.5:b 6.5:- 7:a 8:- 8.5:b 9.5:- 10:a 11:- 11.5:b 12.5:-"},
      {"negative offsets", R"(begin="0s; b.end-0.5s" dur="2s")", R"(begin="a.end-0.5s" dur="2s")",
       "",
       "0:a 1.5:ab 2:b 3:ab 3.5:a 4.5:ab 5:b 6:ab 6.5:a 7.5:ab 8:b 9:ab 9.5:a 10.5:ab 11:b 12:ab "
       "12.5:a"},
      {"a begin before the one it depends on", R"(begin="4s; b.end+3s" dur="1s")",
       R"(begin="a.begin-1s" dur="1s")", "", "0:- 3:b 4:a 5:- 6:b 7:a 8:- 9:b 10:a 11:- 12:b"},
      {"example 3 of SMIL 3", R"(begin="0; b.begin+2s" dur="3s")", R"(begin="a.begin+2s" dur="3s")",
       "", "0:a 2:ab 3:b 4:ab 5:a 6:ab 7:b 8:ab 9:a 10:ab 11:b 12:ab"},
      {"two starts", R"(begin="0s; 0.5s; b.end" dur="1s")", R"(begin="a.end" dur="1s")", "",
       "0:a 0.5:ab"},
      {"an animation that depends on the cycle", R"(begin="0s; b.end" dur="2s")",
       R"(begin="a.end" dur="2s")", R"(begin="b.begin+0.5s" dur="1s")",
       "0:a 2:b 2.5:bc 3.5:b 4:a 6:b 6.5:bc 7.5:b 8:a 10:b 10.5:bc 11.5:b 12:a"},
      {"an animation that begins before the cycle it depends on", R"(begin="1.5s; b.end" dur="2s")",
       R"(begin="a.end" dur="2s")", R"(begin="1s; a.begin-1s" dur="0.25s")",
       "0:- 0.5:c 0.75:- 1:c 1.25:- 1.5:a 3.5:b 4.5:bc 4.75:b 5.5:a 7.5:b 8.5:bc 8.75:b 9.5:a "
       "11.5:b 12.5:bc 12.75:b"},
      {"an animation outside the cycle", R"(begin="0s; b.end" dur="3s")",
       R"(begin="a.end" dur="3s")", R"(begin="1s; 8s" dur="1s")",
       "0:a 1:ac 2:a 3:b 6:a 8:ac 9:b 12:a"},
      {"an end that cuts each interval short", R"(begin="0s; b.end" dur="3s" end="b.begin; 100s")",
       R"(begin="a.begin+2s" dur="1s")", "", "0:a 2:b 3:a 5:b 6:a 8:b 9:a 11:b 12:a"},
  };
  for (const Case& test : cases) {
    SCOPED_TRACE(test.name);
    auto document = ParseCycle(test.a, test.b, test.c);
    EXPECT_THAT(Activity(document), StrEq(test.activity));
  }
}

/// @test An animation that depends on the end of an animation in a cycle runs in every lap, also if
/// each lap cuts that end short.
TEST(SVGAnimationElementTests, TimingCycleKeepsDependentsRunning) {
  constexpr std::string_view kOthers = R"(
      <set attributeName="height" to="1" begin="0s" dur="1s"/>
      <set attributeName="height" to="1" begin="1s" dur="1s"/>
      <set attributeName="height" to="1" begin="2s" dur="1s"/>)";
  for (const std::string_view others : {std::string_view(), kOthers}) {
    SCOPED_TRACE(others.empty() ? "alone" : "with other animations");
    auto itself = ParseCycle(R"(begin="0s; a.begin+2s" dur="2.5s")",
                             R"(begin="a.end-1s" dur="0.5s")", "", others);
    auto two = ParseCycle(R"(begin="0s; b.begin+1s" dur="3s")", R"(begin="a.begin+1s" dur="1s")",
                          R"(begin="a.end-1.5s" dur="0.25s")", others);
    for (int lap = 0; lap < 60; ++lap) {
      SCOPED_TRACE(lap);
      const double begin = 2.0 * lap;
      // Cutting `a` short at the next lap's begin does not move a dependent whose planned start
      // already occurred before the restart.
      EXPECT_THAT(ActiveAt(itself, begin + 0.875), StrEq("a"));
      EXPECT_THAT(ActiveAt(itself, begin + 1.125), StrEq("a"));
      EXPECT_THAT(ActiveAt(itself, begin + 1.625), StrEq("ab"));
      EXPECT_THAT(ActiveAt(two, begin + 0.625), StrEq("a"));
      EXPECT_THAT(ActiveAt(two, begin + 0.875), StrEq("a"));
      EXPECT_THAT(ActiveAt(two, begin + 1.125), StrEq("ab"));
      EXPECT_THAT(ActiveAt(two, begin + 1.625), StrEq("abc"));
    }
  }
}

/// @test A cycle that cannot go on ends, and one without a start does not begin.
TEST(SVGAnimationElementTests, TimingCycleEnds) {
  struct Case {
    std::string_view name;  // This and the timings refer to string literals.
    std::string_view a;
    std::string_view b;
    std::string_view c;
    std::string_view activity;
  };
  const std::vector<Case> cases = {
      {"itself, without a start", R"(begin="a.end" dur="1s")", "", R"(dur="1s")", "0:c 1:-"},
      {"two, without a start", R"(begin="b.end" dur="1s")", R"(begin="a.end" dur="1s")",
       R"(begin="1s" dur="1s")", "0:- 1:c 2:-"},
      {"a lap without duration", R"(begin="0s; b.end-2s" dur="1s")", R"(begin="a.end" dur="1s")",
       "", "0:a 1:b 2:-"},
      {"backwards", R"(begin="4s; b.end-3s" dur="1s")", R"(begin="a.end" dur="1s")", "",
       "0:- 4:a 5:b 6:-"},
      {"example 4 of SMIL 3", R"(begin="0; b.begin-1s" dur="10s")",
       R"(begin="a.begin-1s" dur="10s")", "", "0:ab 9:a 10:-"},
      {"no end is left", R"(begin="0s; b.end" end="a.begin+1s")", R"(begin="a.end" dur="1s")", "",
       "0:a 1:b 2:-"},
      {"no end is left, by the other one", R"(begin="0s; b.end" end="b.begin")",
       R"(begin="a.begin+2s" dur="1s")", "", "0:a 2:b 3:-"},
      {"ends of each other", R"(begin="0s; b.end" dur="3s" end="b.begin")",
       R"(begin="a.begin+2s" dur="2s" end="a.end+1s")", "", "0:a 2:b 3:-"},
      {"an interval of zero length", R"(begin="0s; b.end" end="a.begin")",
       R"(begin="a.end" dur="1s")", "", "0:b 1:-"},
      {"only intervals of zero length", R"(begin="0s; b.end" end="a.begin")",
       R"(begin="a.end" end="b.begin")", R"(dur="3s")", "0:c 3:-"},
      {"restart never", R"(begin="0s; b.end" dur="1s" restart="never")",
       R"(begin="a.end" dur="1s")", "", "0:a 1:b 2:-"},
      {"restart whenNotActive", R"(begin="0s; b.begin+1s" dur="3s" restart="whenNotActive")",
       R"(begin="a.begin+1s" dur="1s")", "", "0:a 1:ab 2:a 3:-"},
  };
  for (const Case& test : cases) {
    SCOPED_TRACE(test.name);
    auto document = ParseCycle(test.a, test.b, test.c);
    EXPECT_THAT(Activity(document), StrEq(test.activity));
  }
}

/// @test A cycle gives the same result at a time whether the document was played or sought to it.
TEST(SVGAnimationElementTests, TimingCycleSeeks) {
  auto document = ParseCycle(R"(begin="0s; c.end" dur="1s")", R"(begin="a.end" dur="1s")",
                             R"(begin="b.end" dur="1s")");
  for (const auto& [time, active] :
       std::vector<std::pair<double, std::string_view>>{{100.625, "b"},
                                                        {1000.625, "b"},
                                                        {3600.625, "a"},
                                                        {3.625, "a"},
                                                        {0.625, "a"},
                                                        {-1, "-"},
                                                        {2.625, "c"}}) {
    SCOPED_TRACE(time);
    EXPECT_THAT(ActiveAt(document, time), StrEq(active));
  }
}

/// @test Start times and events of a cycle, at the current time and far ahead.
TEST(SVGAnimationElementTests, TimingCycleQueries) {
  auto document = ParseCycle(R"(begin="0s; b.end" dur="1s")", R"(begin="a.end" dur="1s")",
                             R"(begin="b.begin" dur="0.5s")");
  const SVGAnimationElement a = AnimationById(document, "#a");
  const SVGAnimationElement b = AnimationById(document, "#b");
  const SVGAnimationElement c = AnimationById(document, "#c");
  for (const auto& [time, startA, startB, startC] :
       std::vector<std::tuple<double, double, double, double>>{{0, 0, 1, 1},
                                                               {0.5, 0, 1, 1},
                                                               {1.75, 2, 1, 3},
                                                               {1000.5, 1000, 1001, 1001},
                                                               {3.25, 4, 3, 3}}) {
    SCOPED_TRACE(time);
    document.setTime(time);
    EXPECT_THAT(a.getStartTime(), Optional(startA));
    EXPECT_THAT(b.getStartTime(), Optional(startB));
    EXPECT_THAT(c.getStartTime(), Optional(startC));
  }

  document.setTime(0);
  const SVGAnimationEventBatch batch = document.animationEvents(999.5, 1001);
  EXPECT_THAT(batch.complete, Eq(true));
  std::vector<Boundary> boundaries;
  for (const SVGAnimationEvent& event : batch.events) {
    boundaries.push_back({event.type, event.time});
  }
  EXPECT_THAT(boundaries, testing::UnorderedElementsAre(End(1000), Begin(1000), End(1001),
                                                        Begin(1001), Begin(1001)));
}

/// @test Start times before a cycle begins take the first end into account.
TEST(SVGAnimationElementTests, TimingCycleQueriesBeforeTheBegin) {
  auto document = ParseCycle(R"(begin="b.end" dur="1s")",
                             R"(begin="1.5s; a.begin+2s" end="b.begin+0.25s" dur="1s")");
  for (const double time : {0.0, 1.0, 1.625}) {
    SCOPED_TRACE(time);
    document.setTime(time);
    EXPECT_THAT(AnimationById(document, "#a").getStartTime(), Optional(1.75));
    EXPECT_THAT(AnimationById(document, "#b").getStartTime(), Optional(1.5));
  }
}

/// @test An animation can begin when only a later lap of a cycle supplies its end. The next frame
/// time includes that begin.
TEST(SVGAnimationElementTests, TimingCycleNextFrameTime) {
  auto document =
      ParseCycle(R"(begin="1s; c.end-0.25s" dur="2s")", R"(begin="a.end-0.25s" dur="1s")",
                 R"(begin="b.end-0.25s" dur="2s")",
                 R"(<set attributeName="height" to="1" begin="5s" end="a.begin-0.5s" dur="9s"/>)");
  EXPECT_THAT(NextFrameTimes(document, 9), ElementsAre(1, 2.75, 3, 3.5, 3.75, 5, 5.25, 5.5, 7));
}

/// @test The same, if the animation begins at the end of its previous interval.
TEST(SVGAnimationElementTests, TimingCycleNextFrameTimeAtTheLastEnd) {
  auto document = ParseCycle(R"(begin="0s; a.begin+6s" dur="1s")", "", "",
                             R"(<animate attributeName="y" from="0" to="9" begin="0s; 5s"
                                         end="a.begin-1s" dur="2s" min="5s" fill="freeze"/>)");
  document.setTime(2);
  EXPECT_THAT(components::AnimationSystem().nextAnimationFrameTime(document.registry()),
              Optional(5));
}

/// @test A begin after the last end is not a frame time if no cycle can supply another end.
TEST(SVGAnimationElementTests, TimingCycleNextFrameTimeWithFixedEnd) {
  auto document =
      ParseCycle(R"(begin="0s; a.begin+4s" dur="1s")", "", "",
                 R"(<set attributeName="height" to="1" begin="a.begin+0.5s" end="1s" dur="9s"/>)");
  EXPECT_THAT(NextFrameTimes(document, 6), ElementsAre(0.5, 1, 4, 5, 8, 9));
}

/// @test A begin that `restart` rules out is not a frame time.
TEST(SVGAnimationElementTests, TimingCycleNextFrameTimeWithRestart) {
  constexpr std::string_view kCycle = R"(begin="0s; a.begin+4s" dur="1s")";
  auto never = ParseCycle(kCycle, "", "",
                          R"(<set attributeName="height" to="1" begin="0.5s; 7s"
                                  end="a.begin-1.5s" dur="9s" restart="never"/>)");
  EXPECT_THAT(NextFrameTimes(never, 7), ElementsAre(0.5, 1, 2.5, 4, 5, 8, 9));
  auto whenNotActive = ParseCycle(kCycle, "", "",
                                  R"(<set attributeName="height" to="1" begin="0.5s; 7s"
                                          end="a.begin-1.5s" dur="9s" min="9s"
                                          restart="whenNotActive"/>)");
  EXPECT_THAT(NextFrameTimes(whenNotActive, 7), ElementsAre(0.5, 1, 4, 5, 8, 9, 9.5));
}

/// @test A document edited while a cycle runs behaves like the edited markup.
TEST(SVGAnimationElementTests, TimingCycleFollowsEdits) {
  constexpr std::string_view kFirst = R"(begin="0s; b.end" dur="1s")";
  auto document = ParseCycle(kFirst, R"(begin="a.end" dur="1s")");
  EXPECT_THAT(ActiveAt(document, 5.125), StrEq("b"));

  AnimationById(document, "#b").setAttribute("dur", "2s");
  auto expected = ParseCycle(kFirst, R"(begin="a.end" dur="2s")");
  EXPECT_THAT(Activity(document), StrEq("0:a 1:b 3:a 4:b 6:a 7:b 9:a 10:b 12:a"));
  EXPECT_THAT(Activity(expected), StrEq("0:a 1:b 3:a 4:b 6:a 7:b 9:a 10:b 12:a"));

  AnimationById(document, "#a").setAttribute("begin", "0s");
  EXPECT_THAT(Activity(document), StrEq("0:a 1:b 3:-"));

  AnimationById(document, "#a").setAttribute("begin", "0s; b.end");
  document.querySelector("#b")->remove();
  EXPECT_THAT(Activity(document), StrEq("0:a 1:-"));
}

/// @test A cycle without a start runs after `beginElement`.
TEST(SVGAnimationElementTests, BeginElementStartsTimingCycle) {
  auto document = ParseCycle(R"(begin="b.end" dur="1s")", R"(begin="a.end" dur="1s")");
  document.setTime(2);
  EXPECT_THAT(AnimationById(document, "#a").beginElement(), Eq(true));
  EXPECT_THAT(Activity(document), StrEq("0:- 2:a 3:b 4:a 5:b 6:a 7:b 8:a 9:b 10:a 11:b 12:a"));
}

/// @test Begin and end calls at the same document time. The end belongs to the interval that is
/// over at that time, if there is one.
TEST(SVGAnimationElementTests, BeginAndEndElementAtTheSameTime) {
  const auto run = [](std::string_view timing, bool endFirst) {
    auto document = ParseTiming(timing);
    SVGAnimationElement animation = AnimationById(document, "#a");
    document.setTime(2);
    for (const bool end : {endFirst, !endFirst}) {
      EXPECT_THAT(end ? animation.endElement() : animation.beginElement(), Eq(true));
    }
    return Boundaries(document);
  };
  constexpr std::string_view kIdle = R"(begin="indefinite" dur="10s")";
  EXPECT_THAT(run(kIdle, true), ElementsAre(Begin(2), End(12)));
  EXPECT_THAT(run(kIdle, false), ElementsAre(Begin(2), End(2)));
  EXPECT_THAT(run(R"(begin="0s" dur="10s" restart="whenNotActive")", true),
              ElementsAre(Begin(0), End(2), Begin(2), End(12)))
      << "The end belongs to the interval that was active";
  EXPECT_THAT(run(R"(begin="0s" dur="10s")", true),
              ElementsAre(Begin(0), End(2), Begin(2), End(12)));
  EXPECT_THAT(run(R"(begin="0s" dur="10s")", false),
              ElementsAre(Begin(0), End(2), Begin(2), End(12)))
      << "The end belongs to the interval that the begin cut short";
  EXPECT_THAT(run(R"(begin="0s" dur="2s")", true), ElementsAre(Begin(0), End(2), Begin(2), End(4)))
      << "A restart when the animation ends";
}

/// @test `beginElement` is subject to `restart`.
TEST(SVGAnimationElementTests, BeginElementHonorsRestart) {
  for (const auto& [restart, expected] :
       {std::pair{"always", 1.0}, std::pair{"whenNotActive", 0.0}, std::pair{"never", 0.0}}) {
    SCOPED_TRACE(restart);
    auto document = ParseTiming(R"(dur="5s" restart=")" + std::string(restart) + "\"");
    SVGAnimationElement animation = AnimationById(document, "#a");
    document.setTime(1);
    animation.beginElement();
    EXPECT_THAT(animation.getStartTime(), Optional(expected));
  }
}

/// @test `href` reads the authored reference, preferring `href` over `xlink:href`.
TEST(SVGMPathElementTests, Href) {
  auto document = ParseContent(R"(
    <animateMotion>
      <mpath id="none"/><mpath id="plain" href="#a"/><mpath id="legacy" xlink:href="#b"/>
      <mpath id="both" href="#a" xlink:href="#b"/><mpath id="empty" href="" xlink:href="#b"/>
    </animateMotion>)");
  const auto href = [&](std::string_view selector) {
    return document.querySelector(selector).value().cast<SVGMPathElement>().href();
  };
  EXPECT_THAT(href("#none"), Eq(std::nullopt));
  EXPECT_THAT(href("#plain"), Optional(Eq("#a")));
  EXPECT_THAT(href("#legacy"), Optional(Eq("#b")));
  EXPECT_THAT(href("#both"), Optional(Eq("#a")));
  EXPECT_THAT(href("#empty"), Optional(Eq("")));
}

/// @test `setHref` updates the attribute and the path the motion follows.
TEST(SVGMPathElementTests, SetHref) {
  auto document = ParseContent(R"(
    <path id="down" d="M0 0V100"/><path id="right" d="M0 0H100"/>
    <rect id="r"><animateMotion dur="2s">
      <mpath id="reference" xlink:href="#right"/>
    </animateMotion></rect>)");
  SVGMPathElement reference = document.querySelector("#reference").value().cast<SVGMPathElement>();
  EXPECT_THAT(MotionAtOneSecond(document), Optional(StrEq("translate(50, 0)")));

  reference.setHref("#down");
  EXPECT_THAT(reference.href(), Optional(Eq("#down")));
  EXPECT_THAT(reference.getAttribute("href"), Optional(Eq("#down")));
  EXPECT_THAT(MotionAtOneSecond(document), Optional(StrEq("translate(0, 50)")));

  reference.setHref(std::nullopt);
  EXPECT_THAT(reference.getAttribute("href"), Eq(std::nullopt));
  EXPECT_THAT(reference.href(), Optional(Eq("#right")));
  EXPECT_THAT(MotionAtOneSecond(document), Optional(StrEq("translate(50, 0)")));
}

TEST(SVGAnimationElementTests, MaskToOnlyAnimationPreservesBaseMaskReference) {
  auto document = ParseContent(R"svg(
    <defs>
      <mask id="m1"><rect width="10" height="10" fill="white"/></mask>
      <mask id="m2"><rect width="10" height="10" fill="white"/></mask>
    </defs>
    <style>#target { mask: url(#m1); }</style>
    <rect id="target" width="10" height="10">
      <animate attributeName="mask" to="url(#m2)" begin="0s" dur="2s"/>
    </rect>)svg");

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  // Populate ComputedStyleComponent so AnimationBaseValue reads the cascaded CSS `mask` value.
  std::ignore = targetEl->getComputedStyle();

  const Entity target = targetEl->entityHandle().entity();
  const auto maskOverrideAt = [&](double time) -> std::optional<std::string> {
    components::AnimationSystem().advance(document.registry(), time);
    const auto* values = document.registry().try_get<components::AnimatedValuesComponent>(target);
    if (values == nullptr || !values->overrides.contains("mask")) {
      return std::nullopt;
    }
    return values->overrides.at("mask");
  };

  EXPECT_THAT(
      maskOverrideAt(0.25),
      Optional(StrEq(
          R"(url("#m1") left 0% top 0% / auto auto repeat repeat border-box add match-source)")));
  EXPECT_THAT(maskOverrideAt(1.5), Optional(StrEq("url(#m2)")));
}

TEST(SVGAnimationElementTests, MaskLonghandSetAnimationAppliesToComputedStyle) {
  auto document = ParseContent(R"svg(
    <defs>
      <mask id="m"><rect width="10" height="10" fill="white"/></mask>
    </defs>
    <rect id="target" width="10" height="10">
      <set attributeName="mask-image" to="url(#m)" begin="0s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});
  components::AnimationSystem().advance(document.registry(), 0.5);

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const PropertyRegistry& computed = targetEl->getComputedStyle();
  const auto maskImages = computed.maskImage.get();
  ASSERT_THAT(maskImages, Optional(testing::SizeIs(1)));
  EXPECT_THAT((*maskImages)[0].value, testing::VariantWith<Reference>(Reference("#m")));

  // Raw XML presentation-attribute parsing must still reject CSS-only properties, while
  // animation overrides accept valid CSS syntax and reject unknown names or unitless CSS lengths.
  PropertyRegistry rawAttr;
  EXPECT_THAT(rawAttr.parsePresentationAttribute("mask-image", "url(#m)"), ParseResultIs(false));
  EXPECT_THAT(rawAttr.parsePresentationAttribute("mix-blend-mode", "multiply"),
              ParseResultIs(false));
  EXPECT_THAT(rawAttr.parsePresentationAttribute("font", "24px serif"), ParseResultIs(false));
  EXPECT_THAT(rawAttr.parseAnimatedCssProperty("not-a-property", "value"), Eq(false));
  EXPECT_THAT(rawAttr.parseAnimatedCssProperty("font", "24 serif"), Eq(false));
  EXPECT_THAT(rawAttr.parseAnimatedCssProperty("font", "24px serif"), Eq(true));
}

// SVG Animations allows any CSS property in `attributeName`, including the `vertical-align`
// shorthand as well as its longhands.
TEST(SVGAnimationElementTests, VerticalAlignShorthandAndLonghandsAnimate) {
  auto document = ParseContent(R"svg(
    <style>tspan { vertical-align: middle 3px }</style>
    <text>
      <tspan id="shorthand">a<animate attributeName="vertical-align"
          values="text-top 7px;text-top 7px" begin="0s" dur="2s"/></tspan>
      <tspan id="longhand">b<animate attributeName="baseline-shift"
          values="7px;7px" begin="0s" dur="2s"/></tspan>
    </text>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});
  components::AnimationSystem().advance(document.registry(), 1.0);

  const auto shorthand = document.querySelector("#shorthand");
  const auto longhand = document.querySelector("#longhand");
  ASSERT_THAT(shorthand, Optional(testing::_));
  ASSERT_THAT(longhand, Optional(testing::_));
  EXPECT_THAT(shorthand->getComputedStyle().alignmentBaseline.get(),
              Optional(DominantBaseline::TextTop));
  EXPECT_THAT(shorthand->getComputedStyle().baselineShift.get(),
              Optional(BaselineShift(Lengthd(7.0, Lengthd::Unit::Px))));
  EXPECT_THAT(longhand->getComputedStyle().alignmentBaseline.get(),
              Optional(DominantBaseline::Middle));
  EXPECT_THAT(longhand->getComputedStyle().baselineShift.get(),
              Optional(BaselineShift(Lengthd(7.0, Lengthd::Unit::Px))));
}

// CSS cannot interpolate between `auto` and a length, so the value changes at half the duration.
TEST(SVGAnimationElementTests, InlineSizeToAnimationFromAutoIsDiscrete) {
  const auto sampleAt = [](std::string_view attributes, double time) {
    auto document =
        ParseContent("<text " + std::string(attributes) +
                     R"(><animate attributeName="inline-size" to="200px" dur="2s"/>A</text>)");
    document.registry().ctx().erase<components::AnimationStyleContext>();
    document.registry().ctx().emplace<components::AnimationStyleContext>(
        components::AnimationStyleContext{.enabled = true});
    const SVGElement text = document.querySelector("text").value();
    std::ignore = text.getComputedStyle();

    components::AnimationSystem().advance(document.registry(), time);
    document.registry().remove<components::ComputedStyleComponent>(text.entityHandle().entity());
    return text.getComputedStyle().inlineSize.get();
  };

  for (const std::string_view attributes : {"", R"(inline-size="100" style="inline-size: auto")"}) {
    SCOPED_TRACE(attributes);
    EXPECT_THAT(sampleAt(attributes, 0.5), Eq(std::nullopt));
    EXPECT_THAT(sampleAt(attributes, 1.5), Optional(Lengthd(200.0, Lengthd::Unit::Px)));
  }
}

TEST(SVGAnimationElementTests, MaskSizeToOnlyAnimationInterpolatesFromSingleLengthBase) {
  // Sample each timestamp on a fresh document because removing and recomputing
  // ComputedStyleComponent folds the animated override back into the cached base.
  const auto sampleAt = [](double time) -> std::optional<std::vector<MaskSize>> {
    auto document = ParseContent(R"svg(
      <style>#target { mask-size: 10px; }</style>
      <rect id="target" width="10" height="10">
        <animate attributeName="mask-size" to="20px" begin="0s" dur="2s"/>
      </rect>)svg");

    document.registry().ctx().erase<components::AnimationStyleContext>();
    document.registry().ctx().emplace<components::AnimationStyleContext>(
        components::AnimationStyleContext{.enabled = true});

    const auto targetEl = document.querySelector("#target");
    EXPECT_THAT(targetEl, Optional(testing::_));
    if (!targetEl.has_value()) {
      return std::nullopt;
    }
    const Entity target = targetEl->entityHandle().entity();
    // Populate ComputedStyleComponent so AnimationBaseValue reads the cascaded `mask-size: 10px`.
    std::ignore = targetEl->getComputedStyle();

    components::AnimationSystem().advance(document.registry(), time);
    document.registry().remove<components::ComputedStyleComponent>(target);
    return targetEl->getComputedStyle().maskSize.get();
  };

  EXPECT_THAT(sampleAt(0.25),
              Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths,
                                            Lengthd(11.25, Lengthd::Unit::Px), std::nullopt})));
  EXPECT_THAT(sampleAt(1.0),
              Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths,
                                            Lengthd(15.0, Lengthd::Unit::Px), std::nullopt})));
  EXPECT_THAT(sampleAt(1.5),
              Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths,
                                            Lengthd(17.5, Lengthd::Unit::Px), std::nullopt})));
}

TEST(SVGAnimationElementTests, MaskSizeLeadingAutoBaseStaysDiscrete) {
  auto document = ParseContent(R"svg(
    <style>#target { mask-size: auto 20px; }</style>
    <rect id="target" width="10" height="10">
      <animate attributeName="mask-size" to="40px" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();
  std::ignore = targetEl->getComputedStyle();

  components::AnimationSystem().advance(document.registry(), 0.25);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(targetEl->getComputedStyle().maskSize.get(),
              Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths, std::nullopt,
                                            Lengthd(20.0, Lengthd::Unit::Px)})));

  components::AnimationSystem().advance(document.registry(), 1.25);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(targetEl->getComputedStyle().maskSize.get(),
              Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths,
                                            Lengthd(40.0, Lengthd::Unit::Px), std::nullopt})));
}

TEST(SVGAnimationElementTests, MaskSizeMixedUnitAnimationRetainsCssUnits) {
  auto document = ParseContent(R"svg(
    <style>#target { mask-size: 53; }</style>
    <rect id="target" width="100" height="100">
      <animate attributeName="mask-size" from="10px" to="1in" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();

  // Authored unitless nonzero CSS `mask-size` remains rejected.
  PropertyRegistry authoredCheck;
  EXPECT_FALSE(authoredCheck.parseAnimatedCssProperty("mask-size", "53"));

  // At t=1s (midpoint of 10px..96px), the interpolated sample is serialized as `53px`.
  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(targetEl->getComputedStyle().maskSize.get(),
              Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths,
                                            Lengthd(53.0, Lengthd::Unit::Px), std::nullopt})));
}

TEST(SVGAnimationElementTests, MaskPositionMixedUnitAnimationRetainsCssUnits) {
  auto document = ParseContent(R"svg(
    <rect id="target" width="100" height="100">
      <animate attributeName="mask-position" from="10px 0px" to="1in 36pt" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();

  PropertyRegistry authoredCheck;
  EXPECT_FALSE(authoredCheck.parseAnimatedCssProperty("mask-position", "53 24"));

  // At t=1s: x = midpoint(10px, 96px) = 53px; y = midpoint(0px, 48px) = 24px.
  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(targetEl->getComputedStyle().maskPosition.get(),
              Optional(ElementsAre(MaskPosition{
                  RadialClipPath::Position{Lengthd(53.0, Lengthd::Unit::Px), false},
                  RadialClipPath::Position{Lengthd(24.0, Lengthd::Unit::Px), false},
              })));
}

TEST(SVGAnimationElementTests, MaskPositionToOnlyAnimationInterpolatesFromNumericBase) {
  auto document = ParseContent(R"svg(
    <rect id="target" width="100" height="100" style="mask-position: 10px 20px">
      <animate attributeName="mask-position" to="30px 40px" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();
  // Populate ComputedStyleComponent so AnimationBaseValue reads the cascaded `mask-position`.
  std::ignore = targetEl->getComputedStyle();

  // At t=1s: linear midpoint between underlying 10px 20px and to="30px 40px" is 20px 30px
  // (discrete fallback would jump to 30px 40px).
  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(targetEl->getComputedStyle().maskPosition.get(),
              Optional(ElementsAre(MaskPosition{
                  RadialClipPath::Position{Lengthd(20.0, Lengthd::Unit::Px), false},
                  RadialClipPath::Position{Lengthd(30.0, Lengthd::Unit::Px), false},
              })));
}

TEST(SVGAnimationElementTests, MaskOverTheLayerLimitStaysOverItWhileAnimated) {
  // The underlying value of a `to` animation is written out and parsed again. If it were lost, the
  // element would show without a mask until the animated value takes effect.
  std::string layers;
  for (std::size_t i = 0; i <= kMaxMaskLayers; ++i) {
    layers += (i > 0) ? ", " : "";
    layers += "url(#m1)";
  }
  auto document = ParseContent(
      "<rect id=\"target\" width=\"100\" height=\"100\" style=\"mask-image: " + layers +
      R"svg(">
      <animate attributeName="mask-image" to="url(#m3)" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  std::ignore = targetEl->getComputedStyle();

  components::AnimationSystem().advance(document.registry(), 0.25);
  document.registry().remove<components::ComputedStyleComponent>(targetEl->entityHandle().entity());
  const auto images = targetEl->getComputedStyle().maskImage.get();
  ASSERT_THAT(images, Optional(testing::SizeIs(kMaxRetainedMaskLayers)));
  EXPECT_TRUE(MaskImagesExceedLimits(*images));
}

TEST(SVGAnimationElementTests, MaskShorthandToOnlyAnimationPreservesFullBaseLayers) {
  auto document = ParseContent(R"svg(
    <style>
      #target {
        mask: url(#m1) alpha left 10px top 20px / 30px 40px no-repeat content-box padding-box subtract,
              url(#m2) luminance;
      }
    </style>
    <rect id="target" width="100" height="100">
      <animate attributeName="mask" to="url(#m3)" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();
  // Populate ComputedStyleComponent so AnimationBaseValue reads the cascaded `mask` shorthand.
  std::ignore = targetEl->getComputedStyle();

  // During the underlying interval (t=0.25s), all layers and longhands must be preserved.
  components::AnimationSystem().advance(document.registry(), 0.25);
  document.registry().remove<components::ComputedStyleComponent>(target);
  const PropertyRegistry& baseComputed = targetEl->getComputedStyle();
  ASSERT_THAT(baseComputed.maskImage.get(), Optional(testing::SizeIs(2)));
  EXPECT_THAT((*baseComputed.maskImage.get())[0].value,
              testing::VariantWith<Reference>(Reference("#m1")));
  EXPECT_THAT((*baseComputed.maskImage.get())[1].value,
              testing::VariantWith<Reference>(Reference("#m2")));
  EXPECT_THAT(baseComputed.maskMode.get(),
              Optional(ElementsAre(MaskMode::Alpha, MaskMode::Luminance)));
  EXPECT_THAT(baseComputed.maskPosition.get(),
              Optional(ElementsAre(
                  MaskPosition{RadialClipPath::Position{Lengthd(10.0, Lengthd::Unit::Px), false},
                               RadialClipPath::Position{Lengthd(20.0, Lengthd::Unit::Px), false}},
                  MaskPosition{})));
  EXPECT_THAT(
      baseComputed.maskSize.get(),
      Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths, Lengthd(30.0, Lengthd::Unit::Px),
                                    Lengthd(40.0, Lengthd::Unit::Px)},
                           MaskSize{})));
  EXPECT_THAT(
      baseComputed.maskRepeat.get(),
      Optional(ElementsAre(MaskRepeat{MaskRepeatKeyword::NoRepeat, MaskRepeatKeyword::NoRepeat},
                           MaskRepeat{})));
  EXPECT_THAT(baseComputed.maskOrigin.get(),
              Optional(ElementsAre(MaskGeometryBox::ContentBox, MaskGeometryBox::BorderBox)));
  EXPECT_THAT(baseComputed.maskClip.get(),
              Optional(ElementsAre(MaskGeometryBox::PaddingBox, MaskGeometryBox::BorderBox)));
  EXPECT_THAT(baseComputed.maskComposite.get(),
              Optional(ElementsAre(MaskComposite::Subtract, MaskComposite::Add)));

  // After the discrete midpoint (t=1.5s), the animated `to="url(#m3)"` takes effect.
  components::AnimationSystem().advance(document.registry(), 1.5);
  document.registry().remove<components::ComputedStyleComponent>(target);
  const PropertyRegistry& toComputed = targetEl->getComputedStyle();
  ASSERT_THAT(toComputed.maskImage.get(), Optional(testing::SizeIs(1)));
  EXPECT_THAT((*toComputed.maskImage.get())[0].value,
              testing::VariantWith<Reference>(Reference("#m3")));
  EXPECT_THAT(toComputed.maskMode.get(), Optional(ElementsAre(MaskMode::MatchSource)));
}

TEST(SVGAnimationElementTests, MaskSizeMixedPxAndPercentPreservesCalcPercentages) {
  auto document = ParseContent(R"svg(
    <rect id="target" width="200" height="80">
      <animate attributeName="mask-size" from="20px 0px" to="100% 100%" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();

  // At t=1s (midpoint): width is calc(10px + 50%), height is 50%.
  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  const auto sizes = targetEl->getComputedStyle().maskSize.get();
  ASSERT_THAT(sizes, Optional(testing::SizeIs(1)));
  ASSERT_THAT((*sizes)[0].width, Optional(testing::_));
  EXPECT_TRUE((*sizes)[0].width->usesPercentage());
  const FontMetrics metrics;
  const Box2d wideBox{{0, 0}, {200, 80}};
  const Box2d smallBox{{0, 0}, {100, 40}};
  EXPECT_NEAR((*sizes)[0].width->toPixels(wideBox, metrics, Lengthd::Extent::X), 110.0, 1e-6);
  EXPECT_NEAR((*sizes)[0].width->toPixels(smallBox, metrics, Lengthd::Extent::X), 60.0, 1e-6);
  EXPECT_THAT((*sizes)[0].height, Optional(Lengthd(50.0, Lengthd::Unit::Percent)));
}

TEST(SVGAnimationElementTests, MaskPositionMixedPxAndPercentPreservesCalcPercentages) {
  auto document = ParseContent(R"svg(
    <rect id="target" width="200" height="80">
      <animate attributeName="mask-position" from="0px 20px" to="100% 100%" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();

  // At t=1s (midpoint): x is 50%, y is calc(10px + 50%).
  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  const auto positions = targetEl->getComputedStyle().maskPosition.get();
  ASSERT_THAT(positions, Optional(testing::SizeIs(1)));
  EXPECT_FALSE((*positions)[0].x.fromFarEdge);
  EXPECT_EQ((*positions)[0].x.offset, Lengthd(50.0, Lengthd::Unit::Percent));
  EXPECT_FALSE((*positions)[0].y.fromFarEdge);
  EXPECT_TRUE((*positions)[0].y.offset.usesPercentage());
  const FontMetrics metrics;
  const Box2d wideBox{{0, 0}, {200, 80}};
  const Box2d tallBox{{0, 0}, {200, 120}};
  EXPECT_NEAR((*positions)[0].y.offset.toPixels(wideBox, metrics, Lengthd::Extent::Y), 50.0, 1e-6);
  EXPECT_NEAR((*positions)[0].y.offset.toPixels(tallBox, metrics, Lengthd::Extent::Y), 70.0, 1e-6);
}

TEST(SVGAnimationElementTests, MaskSizeMultiLayerAnimationPreservesCommaSeparators) {
  auto document = ParseContent(R"svg(
    <rect id="target" width="100" height="100">
      <animate attributeName="mask-size" from="10px, 20px" to="30px, 40px" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();

  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(
      targetEl->getComputedStyle().maskSize.get(),
      Optional(ElementsAre(
          MaskSize{MaskSize::Mode::Lengths, Lengthd(20.0, Lengthd::Unit::Px), std::nullopt},
          MaskSize{MaskSize::Mode::Lengths, Lengthd(30.0, Lengthd::Unit::Px), std::nullopt})));
}

TEST(SVGAnimationElementTests, MaskPositionMultiLayerAnimationPreservesCommaSeparators) {
  auto document = ParseContent(R"svg(
    <rect id="target" width="100" height="100">
      <animate attributeName="mask-position" from="10px 20px, 30px 40px"
               to="30px 60px, 50px 80px" begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto targetEl = document.querySelector("#target");
  ASSERT_THAT(targetEl, Optional(testing::_));
  const Entity target = targetEl->entityHandle().entity();

  components::AnimationSystem().advance(document.registry(), 1.0);
  document.registry().remove<components::ComputedStyleComponent>(target);
  EXPECT_THAT(
      targetEl->getComputedStyle().maskPosition.get(),
      Optional(ElementsAre(
          MaskPosition{RadialClipPath::Position{Lengthd(20.0, Lengthd::Unit::Px), false},
                       RadialClipPath::Position{Lengthd(40.0, Lengthd::Unit::Px), false}},
          MaskPosition{RadialClipPath::Position{Lengthd(40.0, Lengthd::Unit::Px), false},
                       RadialClipPath::Position{Lengthd(60.0, Lengthd::Unit::Px), false}})));
}

TEST(SVGAnimationElementTests, MaskSizeMismatchedLayerStructureStaysDiscrete) {
  auto document = ParseContent(R"svg(
    <rect id="layerMismatch" width="100" height="100">
      <animate attributeName="mask-size" from="10px 20px" to="30px, 40px" begin="0s" dur="2s"/>
    </rect>
    <rect id="tokenMismatch" width="100" height="100">
      <animate attributeName="mask-size" from="10px, 20px 30px" to="20px 30px, 40px"
               begin="0s" dur="2s"/>
    </rect>
    <rect id="pacedMismatch" width="100" height="100">
      <animate attributeName="mask-size" values="10px 20px; 30px, 40px" calcMode="paced"
               begin="0s" dur="2s"/>
    </rect>)svg");

  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});

  const auto layerEl = document.querySelector("#layerMismatch");
  const auto tokenEl = document.querySelector("#tokenMismatch");
  const auto pacedEl = document.querySelector("#pacedMismatch");
  ASSERT_THAT(layerEl, Optional(testing::_));
  ASSERT_THAT(tokenEl, Optional(testing::_));
  ASSERT_THAT(pacedEl, Optional(testing::_));

  components::AnimationSystem().advance(document.registry(), 0.5);
  document.registry().remove<components::ComputedStyleComponent>(layerEl->entityHandle().entity());
  document.registry().remove<components::ComputedStyleComponent>(tokenEl->entityHandle().entity());
  document.registry().remove<components::ComputedStyleComponent>(pacedEl->entityHandle().entity());
  EXPECT_THAT(
      layerEl->getComputedStyle().maskSize.get(),
      Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths, Lengthd(10.0, Lengthd::Unit::Px),
                                    Lengthd(20.0, Lengthd::Unit::Px)})));
  EXPECT_THAT(tokenEl->getComputedStyle().maskSize.get(),
              Optional(ElementsAre(
                  MaskSize{MaskSize::Mode::Lengths, Lengthd(10.0, Lengthd::Unit::Px), std::nullopt},
                  MaskSize{MaskSize::Mode::Lengths, Lengthd(20.0, Lengthd::Unit::Px),
                           Lengthd(30.0, Lengthd::Unit::Px)})));
  EXPECT_THAT(
      pacedEl->getComputedStyle().maskSize.get(),
      Optional(ElementsAre(MaskSize{MaskSize::Mode::Lengths, Lengthd(10.0, Lengthd::Unit::Px),
                                    Lengthd(20.0, Lengthd::Unit::Px)})));

  components::AnimationSystem().advance(document.registry(), 1.5);
  document.registry().remove<components::ComputedStyleComponent>(layerEl->entityHandle().entity());
  document.registry().remove<components::ComputedStyleComponent>(tokenEl->entityHandle().entity());
  document.registry().remove<components::ComputedStyleComponent>(pacedEl->entityHandle().entity());
  EXPECT_THAT(
      layerEl->getComputedStyle().maskSize.get(),
      Optional(ElementsAre(
          MaskSize{MaskSize::Mode::Lengths, Lengthd(30.0, Lengthd::Unit::Px), std::nullopt},
          MaskSize{MaskSize::Mode::Lengths, Lengthd(40.0, Lengthd::Unit::Px), std::nullopt})));
  EXPECT_THAT(
      tokenEl->getComputedStyle().maskSize.get(),
      Optional(ElementsAre(
          MaskSize{MaskSize::Mode::Lengths, Lengthd(20.0, Lengthd::Unit::Px),
                   Lengthd(30.0, Lengthd::Unit::Px)},
          MaskSize{MaskSize::Mode::Lengths, Lengthd(40.0, Lengthd::Unit::Px), std::nullopt})));
  EXPECT_THAT(
      pacedEl->getComputedStyle().maskSize.get(),
      Optional(ElementsAre(
          MaskSize{MaskSize::Mode::Lengths, Lengthd(30.0, Lengthd::Unit::Px), std::nullopt},
          MaskSize{MaskSize::Mode::Lengths, Lengthd(40.0, Lengthd::Unit::Px), std::nullopt})));
}

namespace {

PropertyRegistry SampleAnimatedCssStyle(std::string_view content, std::string_view selector,
                                        double time) {
  auto document = ParseContent(content);
  document.registry().ctx().erase<components::AnimationStyleContext>();
  document.registry().ctx().emplace<components::AnimationStyleContext>(
      components::AnimationStyleContext{.enabled = true});
  const auto element = document.querySelector(selector);
  EXPECT_THAT(element, Optional(testing::_));
  if (!element.has_value()) {
    return PropertyRegistry{};
  }
  // Populate ComputedStyleComponent before advancing so AnimationBaseValue reads cascaded bases.
  std::ignore = element->getComputedStyle();
  components::AnimationSystem().advance(document.registry(), time);
  document.registry().clear<components::ComputedStyleComponent>();
  return element->getComputedStyle();
}

}  // namespace

TEST(SVGAnimationElementTests, CssOnlyDiscretePropertiesAnimateAndRespectCascade) {
  const std::string_view svg = R"svg(
    <style>
      #important { mix-blend-mode: screen !important; }
      #blend { mix-blend-mode: difference; }
    </style>
    <defs><marker id="m"><path d="M0 0L1 1"/></marker></defs>
    <rect id="important" width="10" height="10">
      <set attributeName="mix-blend-mode" to="multiply" begin="0s"/>
    </rect>
    <g id="blend">
      <set attributeName="mix-blend-mode" to="multiply" begin="0s"/>
      <set attributeName="isolation" to="isolate" begin="0s"/>
      <set attributeName="color-scheme" to="dark" begin="0s"/>
      <set attributeName="clip" to="rect(1px, 2px, 3px, 4px)" begin="0s"/>
      <set attributeName="marker" to="url(#m)" begin="0s"/>
      <set attributeName="font-kerning" to="none" begin="0s"/>
      <set attributeName="font-optical-sizing" to="none" begin="0s"/>
      <set attributeName="font-synthesis-small-caps" to="none" begin="0s"/>
      <set attributeName="font-synthesis-style" to="none" begin="0s"/>
      <set attributeName="font-variant-caps" to="small-caps" begin="0s"/>
      <set attributeName="font-variation-settings" to='"wght" 700' begin="0s"/>
      <set attributeName="overflow-wrap" to="anywhere" begin="0s"/>
      <set attributeName="text-transform" to="full-width" begin="0s"/>
      <set attributeName="white-space-collapse" to="preserve" begin="0s"/>
      <set attributeName="text-emphasis" to="open dot red" begin="0s"/>
      <text id="child">a
        <set attributeName="word-wrap" to="break-word" begin="0s"/>
        <set attributeName="text-decoration-line" to="underline line-through" begin="0s"/>
        <set attributeName="text-decoration-style" to="wavy" begin="0s"/>
      </text>
    </g>)svg";

  const PropertyRegistry important = SampleAnimatedCssStyle(svg, "#important", 0.5);
  EXPECT_THAT(important.mixBlendMode.get(), Optional(MixBlendMode::Screen));

  const PropertyRegistry group = SampleAnimatedCssStyle(svg, "#blend", 0.5);
  EXPECT_THAT(group.mixBlendMode.get(), Optional(MixBlendMode::Multiply));
  EXPECT_THAT(group.isolation.get(), Optional(Isolation::Isolate));
  EXPECT_THAT(group.colorScheme.get(),
              Optional(testing::Field(&SupportedColorSchemes::supported,
                                      SupportedColorSchemes::Supported::Dark)));
  EXPECT_THAT(group.clip.get(), Optional(ClipRect{.isAuto = false,
                                                  .top = Lengthd(1.0, Lengthd::Unit::Px),
                                                  .right = Lengthd(2.0, Lengthd::Unit::Px),
                                                  .bottom = Lengthd(3.0, Lengthd::Unit::Px),
                                                  .left = Lengthd(4.0, Lengthd::Unit::Px)}));
  EXPECT_THAT(group.markerStart.get(), Optional(Reference("#m")));
  EXPECT_THAT(group.markerMid.get(), Optional(Reference("#m")));
  EXPECT_THAT(group.markerEnd.get(), Optional(Reference("#m")));

  const PropertyRegistry child = SampleAnimatedCssStyle(svg, "#child", 0.5);
  EXPECT_THAT(child.fontKerning.get(), Optional(FontKerning::None));
  EXPECT_THAT(child.fontOpticalSizing.get(), Optional(Eq(false)));
  EXPECT_THAT(child.fontSynthesisSmallCaps.get(), Optional(FontSynthesisSmallCaps::None));
  EXPECT_THAT(child.fontSynthesisStyle.get(), Optional(FontSynthesisStyle::None));
  EXPECT_THAT(child.fontVariant.get(), Optional(FontVariant::SmallCaps));
  ASSERT_THAT(child.fontVariationSettings.get(), Optional(testing::_));
  constexpr uint32_t kWghtTag = 0x77676874u;
  EXPECT_THAT(child.fontVariationSettings.get()->value(kWghtTag), Optional(Eq(700.0)));
  EXPECT_THAT(child.overflowWrap.get(), Optional(OverflowWrap::BreakWord));
  EXPECT_THAT(group.overflowWrap.get(), Optional(OverflowWrap::Anywhere));
  EXPECT_THAT(child.textTransform.get(), Optional(TextTransform::FullWidth));
  EXPECT_THAT(child.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::Preserve));
  EXPECT_THAT(child.textEmphasisStyle.get(),
              Optional(testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::OpenDot)));
  EXPECT_THAT(child.textEmphasisColor.get(), Optional(css::Color(css::RGBA(255, 0, 0, 255))));
  EXPECT_THAT(child.textDecoration.get(),
              Optional(TextDecoration::Underline | TextDecoration::LineThrough));
  EXPECT_THAT(child.textDecorationStyle.get(), Optional(TextDecorationStyle::Wavy));
}

TEST(SVGAnimationElementTests, CssOnlyColorPropertiesInterpolateAndUseBaseValue) {
  const std::string_view svg = R"svg(
    <rect id="bgFromTo" width="10" height="10">
      <animate attributeName="background-color" from="red" to="blue" dur="2s"/>
    </rect>
    <rect id="bgToOnly" width="10" height="10" style="background-color: red">
      <animate attributeName="background-color" to="blue" dur="2s"/>
    </rect>
    <text id="decorFromTo">a
      <animate attributeName="text-decoration-color" from="red" to="blue" dur="2s"/>
    </text>
    <text id="decorToOnly" style="color: red">a
      <animate attributeName="text-decoration-color" to="blue" dur="2s"/>
    </text>)svg";

  const css::Color kPurple(css::RGBA(128, 0, 128, 255));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#bgFromTo", 1.0).backgroundColor.get(),
              Optional(kPurple));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#bgToOnly", 1.0).backgroundColor.get(),
              Optional(kPurple));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#decorFromTo", 1.0).textDecorationColor.get(),
              Optional(kPurple));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#decorToOnly", 1.0).textDecorationColor.get(),
              Optional(kPurple));
}

// `vertical-align` has no name for `hanging`, so the longhands stay until the value changes.
TEST(SVGAnimationElementTests, VerticalAlignToAnimationKeepsABaselineItCannotName) {
  const auto sampleAt = [](std::string_view style, double time) {
    const std::string svg = "<text><tspan id='span' style='" + std::string(style) +
                            "'>a<animate attributeName='vertical-align' to='text-top' dur='2s'/>"
                            "</tspan></text>";
    const PropertyRegistry sampled = SampleAnimatedCssStyle(svg, "#span", time);
    return std::pair(sampled.alignmentBaseline.get(), sampled.baselineShift.get());
  };
  const BaselineShift shift(Lengthd(3.0, Lengthd::Unit::Px));
  EXPECT_THAT(sampleAt("alignment-baseline: hanging", 0.5),
              testing::Pair(Optional(DominantBaseline::Hanging), Optional(BaselineShift())));
  EXPECT_THAT(sampleAt("alignment-baseline: hanging; baseline-shift: 3px", 0.5),
              testing::Pair(Optional(DominantBaseline::Hanging), Optional(shift)));
  EXPECT_THAT(sampleAt("alignment-baseline: hanging; baseline-shift: 3px", 1.5),
              testing::Pair(Optional(DominantBaseline::TextTop), Optional(BaselineShift())));
  EXPECT_THAT(sampleAt("baseline-shift: 3px", 0.5),
              testing::Pair(Optional(DominantBaseline::Auto), Optional(shift)));
}

TEST(SVGAnimationElementTests, CssOnlyLengthPropertiesInterpolateMixedUnitsAndPreserveCalc) {
  const std::string_view svg = R"svg(
    <text id="thicknessPxIn">a
      <animate attributeName="text-decoration-thickness" from="10px" to="1in" dur="2s"/>
    </text>
    <text id="thicknessPxPct">a
      <animate attributeName="text-decoration-thickness" from="10px" to="100%" dur="2s"/>
    </text>
    <text id="thicknessToOnly" style="text-decoration-thickness: 4px">a
      <animate attributeName="text-decoration-thickness" to="8px" dur="2s"/>
    </text>
    <text id="indentPxIn">a
      <animate attributeName="text-indent" from="10px" to="1in" dur="2s"/>
    </text>
    <text id="indentPxPct">a
      <animate attributeName="text-indent" from="10px" to="100%" dur="2s"/>
    </text>
    <path id="pathLenPxIn" d="M0 0H10">
      <animate attributeName="path-length" from="10px" to="1in" dur="2s"/>
    </path>
    <path id="pathLenFromNone" d="M0 0H10">
      <animate attributeName="path-length" to="20px" dur="2s"/>
    </path>
    <text id="lhNumber">a
      <animate attributeName="line-height" from="1.2" to="2.0" dur="2s"/>
    </text>
    <text id="lhPxIn">a
      <animate attributeName="line-height" from="10px" to="1in" dur="2s"/>
    </text>
    <text id="lhToOnly" style="line-height: 1.0">a
      <animate attributeName="line-height" to="2.0" dur="2s"/>
    </text>)svg";

  PropertyRegistry unitlessCheck;
  EXPECT_THAT(unitlessCheck.parseAnimatedCssProperty("text-decoration-thickness", "4"), Eq(false));
  EXPECT_THAT(unitlessCheck.parseAnimatedCssProperty("path-length", "20"), Eq(false));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#thicknessPxIn", 1.0).textDecorationThickness.get(),
              Optional(TextDecorationThickness{TextDecorationThickness::Kind::Length,
                                               Lengthd(53.0, Lengthd::Unit::Px)}));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#thicknessToOnly", 1.0).textDecorationThickness.get(),
              Optional(TextDecorationThickness{TextDecorationThickness::Kind::Length,
                                               Lengthd(6.0, Lengthd::Unit::Px)}));
  const auto thicknessPct =
      SampleAnimatedCssStyle(svg, "#thicknessPxPct", 1.0).textDecorationThickness.get();
  ASSERT_THAT(thicknessPct, Optional(testing::_));
  EXPECT_THAT(thicknessPct->kind, Eq(TextDecorationThickness::Kind::Length));
  EXPECT_THAT(thicknessPct->value.usesPercentage(), Eq(true));
  const FontMetrics metrics;
  EXPECT_THAT(thicknessPct->value.toPixels(Box2d{{0, 0}, {100, 100}}, metrics, Lengthd::Extent::X),
              testing::DoubleNear(55.0, 1e-6));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#indentPxIn", 1.0).textIndent.get(),
              Optional(Lengthd(53.0, Lengthd::Unit::Px)));
  const auto indentPct = SampleAnimatedCssStyle(svg, "#indentPxPct", 1.0).textIndent.get();
  ASSERT_THAT(indentPct, Optional(testing::_));
  EXPECT_THAT(indentPct->usesPercentage(), Eq(true));
  EXPECT_THAT(indentPct->toPixels(Box2d{{0, 0}, {100, 100}}, metrics, Lengthd::Extent::X),
              testing::DoubleNear(55.0, 1e-6));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pathLenPxIn", 1.0).pathLength.get(),
              Optional(Lengthd(53.0, Lengthd::Unit::Px)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pathLenFromNone", 0.5).pathLength.get(),
              Eq(std::nullopt));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pathLenFromNone", 1.5).pathLength.get(),
              Optional(Lengthd(20.0, Lengthd::Unit::Px)));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhNumber", 1.0).lineHeight.get(),
              Optional(LineHeight::Number(1.6)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhPxIn", 1.0).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(53.0, Lengthd::Unit::Px))));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhToOnly", 1.0).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));
}

TEST(SVGAnimationElementTests, CssOnlyFontShorthandAnimatesAndPreservesBaseOnToOnly) {
  const std::string_view svg = R"svg(
    <style>
      #importantSize { font-size: 16px !important; }
      #toOnly { font-size: 18px; font-kerning: none; }
    </style>
    <text id="importantSize">a
      <set attributeName="font" to="italic bold 24px serif" begin="0s"/>
    </text>
    <text id="toOnly">b
      <animate attributeName="font" to="24px serif" dur="2s"/>
    </text>)svg";

  const PropertyRegistry important = SampleAnimatedCssStyle(svg, "#importantSize", 0.5);
  EXPECT_THAT(important.fontStyle.get(), Optional(FontStyleValue(FontStyle::Italic)));
  EXPECT_THAT(important.fontWeight.get(), Optional(Eq(700)));
  EXPECT_THAT(important.fontSize.get(), Optional(Lengthd(16.0, Lengthd::Unit::Px)));
  EXPECT_THAT(important.fontFamily.get(), Optional(ElementsAre(RcString("serif"))));

  const PropertyRegistry beforeMid = SampleAnimatedCssStyle(svg, "#toOnly", 0.5);
  EXPECT_THAT(beforeMid.fontSize.get(), Optional(Lengthd(18.0, Lengthd::Unit::Px)));
  EXPECT_THAT(beforeMid.fontKerning.get(), Optional(FontKerning::None));

  const PropertyRegistry afterMid = SampleAnimatedCssStyle(svg, "#toOnly", 1.5);
  EXPECT_THAT(afterMid.fontSize.get(), Optional(Lengthd(24.0, Lengthd::Unit::Px)));
  EXPECT_THAT(afterMid.fontKerning.get(), Optional(FontKerning::Auto));
}

TEST(SVGAnimationElementTests, CssOnlyToOnlyDiscreteAnimationsHoldCascadedBase) {
  const std::string_view svg = R"svg(
    <defs>
      <marker id="m1"><path d="M0 0L1 1"/></marker>
      <marker id="m2"><path d="M0 0L2 2"/></marker>
    </defs>
    <text id="target"
          style="mix-blend-mode: screen; isolation: isolate; font-optical-sizing: none;
                 text-decoration-line: underline; font-variant-caps: small-caps;
                 word-wrap: anywhere; color-scheme: dark; clip: rect(1px, 2px, 3px, 4px);
                 font-variation-settings: 'wght' 700; vertical-align: middle 3px;
                 text-emphasis: filled dot red; marker: url(#m1)">a
      <animate attributeName="mix-blend-mode" to="multiply" dur="2s"/>
      <animate attributeName="isolation" to="auto" dur="2s"/>
      <animate attributeName="font-optical-sizing" to="auto" dur="2s"/>
      <animate attributeName="text-decoration-line" to="overline" dur="2s"/>
      <animate attributeName="font-variant-caps" to="normal" dur="2s"/>
      <animate attributeName="word-wrap" to="normal" dur="2s"/>
      <animate attributeName="color-scheme" to="light" dur="2s"/>
      <animate attributeName="clip" to="auto" dur="2s"/>
      <animate attributeName="font-variation-settings" to="normal" dur="2s"/>
      <animate attributeName="vertical-align" to="text-top 7px" dur="2s"/>
      <animate attributeName="text-emphasis" to="open circle blue" dur="2s"/>
      <animate attributeName="marker" to="url(#m2)" dur="2s"/>
    </text>)svg";

  constexpr uint32_t kWghtTag = 0x77676874u;
  const PropertyRegistry firstHalf = SampleAnimatedCssStyle(svg, "#target", 0.5);
  EXPECT_THAT(firstHalf.mixBlendMode.get(), Optional(MixBlendMode::Screen));
  EXPECT_THAT(firstHalf.isolation.get(), Optional(Isolation::Isolate));
  EXPECT_THAT(firstHalf.fontOpticalSizing.get(), Optional(Eq(false)));
  EXPECT_THAT(firstHalf.textDecoration.get(), Optional(TextDecoration::Underline));
  EXPECT_THAT(firstHalf.fontVariant.get(), Optional(FontVariant::SmallCaps));
  EXPECT_THAT(firstHalf.overflowWrap.get(), Optional(OverflowWrap::Anywhere));
  EXPECT_THAT(firstHalf.colorScheme.get(),
              Optional(testing::Field(&SupportedColorSchemes::supported,
                                      SupportedColorSchemes::Supported::Dark)));
  EXPECT_THAT(firstHalf.clip.get(), Optional(ClipRect{.isAuto = false,
                                                      .top = Lengthd(1.0, Lengthd::Unit::Px),
                                                      .right = Lengthd(2.0, Lengthd::Unit::Px),
                                                      .bottom = Lengthd(3.0, Lengthd::Unit::Px),
                                                      .left = Lengthd(4.0, Lengthd::Unit::Px)}));
  ASSERT_THAT(firstHalf.fontVariationSettings.get(), Optional(testing::_));
  EXPECT_THAT(firstHalf.fontVariationSettings.get()->value(kWghtTag), Optional(Eq(700.0)));
  EXPECT_THAT(firstHalf.alignmentBaseline.get(), Optional(DominantBaseline::Middle));
  EXPECT_THAT(firstHalf.baselineShift.get(),
              Optional(BaselineShift(Lengthd(3.0, Lengthd::Unit::Px))));
  EXPECT_THAT(
      firstHalf.textEmphasisStyle.get(),
      Optional(testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::FilledDot)));
  EXPECT_THAT(firstHalf.textEmphasisColor.get(), Optional(css::Color(css::RGBA(255, 0, 0, 255))));
  EXPECT_THAT(firstHalf.markerStart.get(), Optional(Reference("#m1")));

  const PropertyRegistry secondHalf = SampleAnimatedCssStyle(svg, "#target", 1.5);
  EXPECT_THAT(secondHalf.mixBlendMode.get(), Optional(MixBlendMode::Multiply));
  EXPECT_THAT(secondHalf.isolation.get(), Optional(Isolation::Auto));
  EXPECT_THAT(secondHalf.fontOpticalSizing.get(), Optional(Eq(true)));
  EXPECT_THAT(secondHalf.textDecoration.get(), Optional(TextDecoration::Overline));
  EXPECT_THAT(secondHalf.fontVariant.get(), Optional(FontVariant::Normal));
  EXPECT_THAT(secondHalf.overflowWrap.get(), Optional(OverflowWrap::Normal));
  EXPECT_THAT(secondHalf.colorScheme.get(),
              Optional(testing::Field(&SupportedColorSchemes::supported,
                                      SupportedColorSchemes::Supported::Light)));
  EXPECT_THAT(secondHalf.clip.get(), Optional(ClipRect{}));
  ASSERT_THAT(secondHalf.fontVariationSettings.get(), Optional(testing::_));
  EXPECT_THAT(secondHalf.fontVariationSettings.get()->empty(), Eq(true));
  EXPECT_THAT(secondHalf.alignmentBaseline.get(), Optional(DominantBaseline::TextTop));
  EXPECT_THAT(secondHalf.baselineShift.get(),
              Optional(BaselineShift(Lengthd(7.0, Lengthd::Unit::Px))));
  EXPECT_THAT(
      secondHalf.textEmphasisStyle.get(),
      Optional(testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::OpenCircle)));
  EXPECT_THAT(secondHalf.textEmphasisColor.get(), Optional(css::Color(css::RGBA(0, 0, 255, 255))));
  EXPECT_THAT(secondHalf.markerStart.get(), Optional(Reference("#m2")));
}

TEST(SVGAnimationElementTests, CssOnlyLineHeightNumberAndLengthStepDiscretely) {
  const std::string_view svg = R"svg(
    <text id="numToPx">a
      <animate attributeName="line-height" from="1.5" to="20px" dur="2s"/>
    </text>
    <text id="pxToNum">a
      <animate attributeName="line-height" from="20px" to="1.5" dur="2s"/>
    </text>
    <text id="numToEm">a
      <animate attributeName="line-height" from="1.5" to="2em" dur="2s"/>
    </text>
    <text id="numToPct">a
      <animate attributeName="line-height" from="1.5" to="150%" dur="2s"/>
    </text>
    <text id="zeroNumToPx">a
      <animate attributeName="line-height" from="0" to="20px" dur="2s"/>
    </text>
    <text id="toOnlyFromNum" style="line-height: 1.5">a
      <animate attributeName="line-height" to="20px" dur="2s"/>
    </text>
    <text id="pacedMismatch">a
      <animate attributeName="line-height" values="1.5; 20px; 40px" calcMode="paced" dur="3s"/>
    </text>)svg";

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#numToPx", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#numToPx", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pxToNum", 0.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pxToNum", 1.5).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#numToEm", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));
  // The computed value of a length or percentage is absolute. The font size is 12px.
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#numToEm", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(24.0, Lengthd::Unit::Px))));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#numToPct", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#numToPct", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(18.0, Lengthd::Unit::Px))));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#zeroNumToPx", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(0.0)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#zeroNumToPx", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#toOnlyFromNum", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#toOnlyFromNum", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pacedMismatch", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(1.5)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pacedMismatch", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#pacedMismatch", 2.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(40.0, Lengthd::Unit::Px))));
}

TEST(SVGAnimationElementTests, CssOnlyLineHeightZeroLengthAndEscapedEmphasisStringPreserveType) {
  const std::string_view svg = R"svg(
    <text id="lhZeroLength">a
      <animate attributeName="line-height" from="2em" to="0px" dur="1s" fill="freeze"/>
      <animate attributeName="line-height" to="40px" begin="1s" dur="2s"/>
    </text>
    <text id="lhClampedLength" style="line-height: 10px">a
      <animate attributeName="line-height" by="-20px" dur="2s"/>
    </text>
    <text id="lhZeroNumber">a
      <animate attributeName="line-height" from="2" to="0" dur="1s" fill="freeze"/>
      <animate attributeName="line-height" to="4" begin="1s" dur="2s"/>
    </text>
    <text id="lhClampedNumber" style="line-height: 1">a
      <animate attributeName="line-height" by="-2" dur="2s"/>
    </text>
    <text id="emphasisEscaped" style="text-emphasis-style: '\a &quot;'">a
      <set attributeName="text-emphasis" to="'fallback' blue" dur="2s"/>
      <animate attributeName="text-emphasis-style" to="'x'" dur="2s"/>
    </text>)svg";

  // Frozen 2em -> 0px must stay a length ("0px") so an upper to="40px" interpolates smoothly.
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhZeroLength", 1.0).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(0.0, Lengthd::Unit::Px))));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhZeroLength", 2.0).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));

  // Clamping a negative length preserves length type ("0px"), not unitless number 0.
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhClampedLength", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(0.0, Lengthd::Unit::Px))));

  // Plain numbers remain numbers across zero collapse and clamping.
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhZeroNumber", 1.0).lineHeight.get(),
              Optional(LineHeight::Number(0.0)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhZeroNumber", 2.0).lineHeight.get(),
              Optional(LineHeight::Number(2.0)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#lhClampedNumber", 1.5).lineHeight.get(),
              Optional(LineHeight::Number(0.0)));

  // Serializing a cascaded string containing a newline and quote must escape control characters so
  // the animated override parses and wins over the text-emphasis shorthand.
  const auto escapedFirst =
      SampleAnimatedCssStyle(svg, "#emphasisEscaped", 0.5).textEmphasisStyle.get();
  ASSERT_THAT(escapedFirst, Optional(testing::_));
  EXPECT_THAT(escapedFirst->kind, Eq(TextEmphasisStyle::Kind::String));
  EXPECT_THAT(escapedFirst->text, Eq(RcString("\n\"")));

  const auto escapedSecond =
      SampleAnimatedCssStyle(svg, "#emphasisEscaped", 1.5).textEmphasisStyle.get();
  ASSERT_THAT(escapedSecond, Optional(testing::_));
  EXPECT_THAT(escapedSecond->kind, Eq(TextEmphasisStyle::Kind::String));
  EXPECT_THAT(escapedSecond->text, Eq(RcString("x")));
}

TEST(SVGAnimationElementTests, CssOnlyLineHeightMathNumbersInterpolateAsNumbers) {
  const std::string_view svg = R"svg(
    <text id="mathToPlain">a
      <animate attributeName="line-height" from="calc(1 + 1)" to="4" dur="2s"/>
    </text>
    <text id="mathToMath">a
      <animate attributeName="line-height" from="calc(1 + 1)" to="calc(2 * 2)" dur="2s"/>
    </text>
    <text id="ratioOfLengths" style="font-size: 10px">a
      <animate attributeName="line-height" from="calc(2em / 10px)" to="4" dur="2s"/>
    </text>
    <text id="negativeFrom">a
      <animate attributeName="line-height" from="calc(0 - 2)" to="4" dur="2s"/>
    </text>
    <text id="toOnly" style="line-height: 2">a
      <animate attributeName="line-height" to="calc(2 * 2)" dur="2s"/>
    </text>
    <text id="byOnly" style="line-height: 2">a
      <animate attributeName="line-height" by="calc(1 + 1)" dur="2s"/>
    </text>
    <text id="negativeBy" style="line-height: 4">a
      <animate attributeName="line-height" by="calc(1 - 3)" dur="2s"/>
    </text>)svg";

  for (const std::string_view selector :
       {"#mathToPlain", "#mathToMath", "#ratioOfLengths", "#toOnly", "#byOnly", "#negativeBy"}) {
    EXPECT_THAT(SampleAnimatedCssStyle(svg, selector, 1.0).lineHeight.get(),
                Optional(LineHeight::Number(3.0)))
        << selector;
  }
  // The range of the property applies to the value of the function: from 0 to 4.
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#negativeFrom", 1.0).lineHeight.get(),
              Optional(LineHeight::Number(2.0)));
}

TEST(SVGAnimationElementTests, CssOnlyLineHeightMathNumbersHavePacedDistances) {
  const std::string_view svg = R"svg(
    <text id="paced">a
      <animate attributeName="line-height" values="calc(1 + 1); 3; 6" calcMode="paced" dur="4s"/>
    </text>)svg";

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#paced", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(2.5)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#paced", 2.5).lineHeight.get(),
              Optional(LineHeight::Number(4.5)));
}

TEST(SVGAnimationElementTests, CssOnlyLineHeightMathNumberAndLengthStepDiscretely) {
  const std::string_view svg = R"svg(
    <text id="mathToPx">a
      <animate attributeName="line-height" from="calc(1 + 1)" to="20px" dur="2s"/>
    </text>)svg";

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#mathToPx", 0.5).lineHeight.get(),
              Optional(LineHeight::Number(2.0)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#mathToPx", 1.5).lineHeight.get(),
              Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));
}

TEST(SVGAnimationElementTests, CssOnlyPacedPercentagesOfTextReferToTheFontSize) {
  const std::string_view svg = R"svg(
    <svg width="100" height="100" viewBox="0 0 100 100">
      <text id="target" style="font-size: 10px">a
        <animate attributeName="line-height" values="100%; 20px; 30px" calcMode="paced" dur="2s"/>
        <animate attributeName="text-decoration-thickness" values="100%; 20px; 30px"
                 calcMode="paced" dur="2s"/>
        <animate attributeName="text-underline-offset" values="100%; 20px; 30px"
                 calcMode="paced" dur="2s"/>
      </text>
    </svg>)svg";

  // 100% is 10px, so that both steps have a length of 10px.
  const PropertyRegistry middle = SampleAnimatedCssStyle(svg, "#target", 1.0);
  const Lengthd expected(20.0, Lengthd::Unit::Px);
  EXPECT_THAT(middle.lineHeight.get(), Optional(LineHeight::Length(expected)));
  EXPECT_THAT(middle.textDecorationThickness.get(),
              Optional(TextDecorationThickness{TextDecorationThickness::Kind::Length, expected}));
  EXPECT_THAT(middle.textUnderlineOffset.get(),
              Optional(TextUnderlineOffset{TextUnderlineOffset::Kind::Length, expected}));
}

TEST(SVGAnimationElementTests, CssOnlyPacedTextIndentPercentagesReferToTheInlineSize) {
  const std::string_view svg = R"svg(
    <svg width="100" height="100" viewBox="0 0 100 100">
      <text id="wrapped" style="font-size: 10px; inline-size: 50px">a
        <animate attributeName="text-indent" values="100%; 60px; 70px" calcMode="paced" dur="2s"/>
      </text>
      <text id="unwrapped" style="font-size: 10px">a
        <animate attributeName="text-indent" values="100%; 20px; 40px" calcMode="paced" dur="2s"/>
      </text>
    </svg>)svg";

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#wrapped", 1.0).textIndent.get(),
              Optional(Lengthd(60.0, Lengthd::Unit::Px)));
  // Without an inline size there is no wrapping area, and layout resolves percentages to 0.
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#unwrapped", 1.0).textIndent.get(),
              Optional(Lengthd(20.0, Lengthd::Unit::Px)));
}

TEST(SVGAnimationElementTests, PacedStrokePercentagesReferToTheViewport) {
  const std::string_view svg = R"svg(
    <svg width="100" height="100" viewBox="0 0 100 100">
      <rect id="target" width="10" height="10" style="font-size: 10px">
        <animate attributeName="stroke-width" values="100%; 110px; 120px" calcMode="paced"
                 dur="2s"/>
        <animate attributeName="stroke-dashoffset" values="100%; 110px; 120px" calcMode="paced"
                 dur="2s"/>
      </rect>
    </svg>)svg";

  const PropertyRegistry middle = SampleAnimatedCssStyle(svg, "#target", 1.0);
  EXPECT_THAT(middle.strokeWidth.get(), Optional(Lengthd(110.0, Lengthd::Unit::Px)));
  EXPECT_THAT(middle.strokeDashoffset.get(), Optional(Lengthd(110.0, Lengthd::Unit::Px)));
}

TEST(SVGAnimationElementTests, CssOnlyColorSchemeBaseKeepsEscapedNames) {
  const std::string_view svg = R"svg(
    <g id="single" style="color-scheme: custom\ dark">
      <animate attributeName="color-scheme" to="light" dur="2s"/>
    </g>
    <g id="list" style="color-scheme: custom\ dark light only">
      <animate attributeName="color-scheme" to="light" dur="2s"/>
    </g>)svg";

  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#single", 0.5).colorScheme.get(),
              Optional(SupportedColorSchemes::FromNames({"custom dark"}, /*only=*/false)));
  EXPECT_THAT(SampleAnimatedCssStyle(svg, "#list", 0.5).colorScheme.get(),
              Optional(SupportedColorSchemes::FromNames({"custom dark", "light"}, /*only=*/true)));
}

/// Sets a shorthand and one of its longhands on the same element, in both orders in the document.
TEST(SVGAnimationElementTests, LonghandWinsOverItsShorthandInAnyOrder) {
  struct Case {
    std::string_view shorthand;
    std::string_view shorthandValue;
    std::string_view longhand;
    std::string_view longhandValue;
  };
  constexpr auto kCases = std::to_array<Case>({
      {"text-emphasis", "'s' blue", "text-emphasis-style", "'l'"},
      {"text-emphasis", "'s' blue", "text-emphasis-color", "red"},
      {"marker", "url(#s)", "marker-start", "url(#l)"},
      {"marker", "url(#s)", "marker-mid", "url(#l)"},
      {"marker", "url(#s)", "marker-end", "url(#l)"},
      {"font", "italic bold 24px serif", "font-size", "10px"},
      {"font", "italic bold 24px serif", "font-weight", "300"},
      {"font", "italic bold 24px serif", "font-variant", "small-caps"},
      {"font", "italic bold 24px serif", "line-height", "3"},
      {"font-variant", "normal", "font-variant-caps", "small-caps"},
      {"text-decoration", "underline", "text-decoration-line", "overline"},
      {"text-decoration", "underline", "text-decoration-style", "wavy"},
      {"vertical-align", "text-top 7px", "baseline-shift", "3px"},
      {"word-wrap", "break-word", "overflow-wrap", "anywhere"},
  });

  for (const Case& test : kCases) {
    SCOPED_TRACE(testing::Message() << test.shorthand << " and " << test.longhand);
    const auto set = [](std::string_view name, std::string_view value) {
      return std::format(R"(<set attributeName="{}" to="{}"/>)", name, value);
    };
    const std::string shorthand = set(test.shorthand, test.shorthandValue);
    const std::string longhand = set(test.longhand, test.longhandValue);
    const PropertyRegistry expected = SampleAnimatedCssStyle(
        std::format(R"(<text id="t" style="{}: {}; {}: {}">a</text>)", test.shorthand,
                    test.shorthandValue, test.longhand, test.longhandValue),
        "#t", 0.5);

    for (const std::string& animations : {shorthand + longhand, longhand + shorthand}) {
      SCOPED_TRACE(animations);
      const PropertyRegistry actual =
          SampleAnimatedCssStyle(std::format(R"(<text id="t">a{}</text>)", animations), "#t", 0.5);
      EXPECT_THAT(actual.textEmphasisStyle.get(), Eq(expected.textEmphasisStyle.get()));
      EXPECT_THAT(actual.textEmphasisColor.get(), Eq(expected.textEmphasisColor.get()));
      EXPECT_THAT(actual.markerStart.get(), Eq(expected.markerStart.get()));
      EXPECT_THAT(actual.markerMid.get(), Eq(expected.markerMid.get()));
      EXPECT_THAT(actual.markerEnd.get(), Eq(expected.markerEnd.get()));
      EXPECT_THAT(actual.fontSize.get(), Eq(expected.fontSize.get()));
      EXPECT_THAT(actual.fontStyle.get(), Eq(expected.fontStyle.get()));
      EXPECT_THAT(actual.fontWeight.get(), Eq(expected.fontWeight.get()));
      EXPECT_THAT(actual.fontVariant.get(), Eq(expected.fontVariant.get()));
      EXPECT_THAT(actual.lineHeight.get(), Eq(expected.lineHeight.get()));
      EXPECT_THAT(actual.textDecoration.get(), Eq(expected.textDecoration.get()));
      EXPECT_THAT(actual.textDecorationStyle.get(), Eq(expected.textDecorationStyle.get()));
      EXPECT_THAT(actual.alignmentBaseline.get(), Eq(expected.alignmentBaseline.get()));
      EXPECT_THAT(actual.baselineShift.get(), Eq(expected.baselineShift.get()));
      EXPECT_THAT(actual.overflowWrap.get(), Eq(expected.overflowWrap.get()));
    }
  }
}

}  // namespace donner::svg
