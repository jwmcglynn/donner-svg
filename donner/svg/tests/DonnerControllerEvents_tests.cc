/// @file
/// Tests for the events that \ref donner::svg::DonnerController sends for pointers and the focus.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGAnimationElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGTextContentElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

namespace donner::svg {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;
using testing::Optional;
using Action = DonnerController::PointerAction;
using Input = DonnerController::PointerInput;

/// Two rectangles in a group, one with a link around it, and an instance of a third one.
constexpr std::string_view kDocument = R"(
  <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 100 100">
    <defs><rect id="source" width="10" height="10"/></defs>
    <g id="g">
      <rect id="a" width="20" height="20"/>
      <a id="link" href="#a"><rect id="b" x="20" width="20" height="20"/></a>
    </g>
    <rect id="c" x="40" width="20" height="20" tabindex="0"/>
    <use id="use" href="#source" x="80" y="80"/>
  </svg>)";
const Vector2d kInA(10, 10);
const Vector2d kInB(30, 10);
const Vector2d kInC(50, 10);
const Vector2d kInUse(85, 85);
const Vector2d kEmpty(10, 90);

SVGDocument ParseDocument(std::string_view source) {
  ParseWarningSink warnings;
  ParseResult<SVGDocument> result = parser::SVGParser::ParseSVG(source, warnings);
  EXPECT_THAT(result, NoParseError());
  return std::move(result).result();
}

std::string NameOf(const std::optional<SVGElement>& element) {
  return element ? std::string(element->id()) : "none";
}

/// Runs with and without locking of the document.
class DonnerControllerEventsTest : public testing::TestWithParam<ThreadingMode> {
protected:
  void SetUp() override { document.setThreadingMode(GetParam()); }

  SVGElement element(std::string_view id) { return document.getElementById(id).value(); }

  /// Write a line to \ref log for each event that reaches the document with one of these names.
  void record(const std::vector<std::string_view>& types) {
    for (const std::string_view type : types) {
      document.addEventListener(
          type,
          [this](DomEvent& event) {
            log.push_back(std::string(event.type()) + " " + NameOf(event.target()));
          },
          {.capture = true});
    }
  }

  /// Take the lines that were written since the last call.
  std::vector<std::string> takeLog() { return std::exchange(log, {}); }

  SVGDocument document = ParseDocument(kDocument);
  DonnerController controller{document};
  std::vector<std::string> log;
};

TEST_P(DonnerControllerEventsTest, EventsGoToTheTargetOfAnEarlierFrame) {
  const auto frame = controller.captureHitTest();
  SVGElement moved = element("a");
  moved.setAttribute("x", "60");
  record({"pointerdown", "click"});
  const auto clickAt = [&](const Vector2d& point) {
    controller.dispatchPointerEvent(Action::Down, point, Input(), frame->pointerTargetAt(point));
    return controller
        .dispatchPointerEvent(Action::Up, point, Input(), frame->pointerTargetAt(point))
        .clicked;
  };
  EXPECT_THAT(clickAt(kInA), Optional(moved));
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown a", "click a"));

  clickAt(kInUse);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown use", "click use"));

  moved.remove();
  clickAt(kInA);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown root", "click root"));
  clickAt(kEmpty);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown root", "click root"));
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Leave, kInA, Input(), std::nullopt).target,
              Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, MoveEntersAndLeavesElements) {
  record({"pointerover", "pointerenter", "pointermove", "pointerout", "pointerleave", "mouseover",
          "mouseenter", "mousemove", "mouseout", "mouseleave"});

  EXPECT_THAT(controller.dispatchPointerEvent(Action::Move, kInA).target, Optional(element("a")));
  EXPECT_THAT(takeLog(),
              ElementsAre("pointerover a", "pointerenter root", "pointerenter g", "pointerenter a",
                          "mouseover a", "mouseenter root", "mouseenter g", "mouseenter a",
                          "pointermove a", "mousemove a"));

  controller.dispatchPointerEvent(Action::Move, kInB);
  EXPECT_THAT(takeLog(),
              ElementsAre("pointerout a", "pointerleave a", "pointerover b", "pointerenter link",
                          "pointerenter b", "mouseout a", "mouseleave a", "mouseover b",
                          "mouseenter link", "mouseenter b", "pointermove b", "mousemove b"));

  controller.dispatchPointerEvent(Action::Move, kInB);
  EXPECT_THAT(takeLog(), ElementsAre("pointermove b", "mousemove b"));

  EXPECT_THAT(controller.dispatchPointerEvent(Action::Leave, kInB).target, Eq(std::nullopt));
  EXPECT_THAT(takeLog(),
              ElementsAre("pointerout b", "pointerleave b", "pointerleave link", "pointerleave g",
                          "pointerleave root", "mouseout b", "mouseleave b", "mouseleave link",
                          "mouseleave g", "mouseleave root"));
}

TEST_P(DonnerControllerEventsTest, RelatedTargetIsTheOtherElement) {
  std::vector<std::string> related;
  for (const std::string_view type : {"mouseout", "mouseleave", "mouseover", "mouseenter"}) {
    document.addEventListener(
        type,
        [&](DomEvent& event) {
          related.push_back(std::string(event.type()) + " " + NameOf(event.relatedTarget()));
        },
        {.capture = true});
  }
  controller.dispatchPointerEvent(Action::Move, kInA);
  related.clear();

  controller.dispatchPointerEvent(Action::Move, kInC);

  EXPECT_THAT(related, ElementsAre("mouseout c", "mouseleave c", "mouseleave c", "mouseover a",
                                   "mouseenter a"));
}

TEST_P(DonnerControllerEventsTest, EmptyAreaIsTheRootElement) {
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Move, kEmpty).target,
              Optional(element("root")));
}

TEST_P(DonnerControllerEventsTest, ContentOfUseIsTheUseElement) {
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Move, kInUse).target,
              Optional(element("use")));
}

TEST_P(DonnerControllerEventsTest, PressAndReleaseIsAClick) {
  record({"pointerdown", "mousedown", "focus", "pointerup", "mouseup", "click", "dblclick"});

  controller.dispatchPointerEvent(Action::Down, kInC);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown c", "mousedown c", "focus c"));

  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInC).clicked, Optional(element("c")));
  EXPECT_THAT(takeLog(), ElementsAre("pointerup c", "mouseup c", "click c"));

  Input second;
  second.clickCount = 2;
  controller.dispatchPointerEvent(Action::Down, kInC, second);
  controller.dispatchPointerEvent(Action::Up, kInC, second);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown c", "mousedown c", "pointerup c", "mouseup c",
                                     "click c", "dblclick c"));
}

TEST_P(DonnerControllerEventsTest, ClickOnTwoElementsGoesToTheirCommonAncestor) {
  record({"click"});
  controller.dispatchPointerEvent(Action::Down, kInA);
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInB).clicked, Optional(element("g")));
  EXPECT_THAT(takeLog(), ElementsAre("click g"));
}

TEST_P(DonnerControllerEventsTest, ReleaseWithoutAPressIsNotAClick) {
  record({"click"});
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInA).clicked, Eq(std::nullopt));

  controller.dispatchPointerEvent(Action::Down, kInA);
  controller.dispatchPointerEvent(Action::Cancel, kInA);
  controller.dispatchPointerEvent(Action::Up, kInA);

  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerEventsTest, PressedElementThatWasRemovedIsNotClicked) {
  record({"click"});
  controller.dispatchPointerEvent(Action::Down, kInA);
  element("a").remove();
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInA).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

/// The click goes to an ancestor that both elements have when it is sent.
TEST_P(DonnerControllerEventsTest, ListenerForMouseupCanMoveTheReleasedElement) {
  record({"click"});
  element("b").addEventListener("mouseup", [this](DomEvent&) {
    EXPECT_THAT(element("root").appendChild(element("b")).has_value(), Eq(true));
  });
  controller.dispatchPointerEvent(Action::Down, kInA);
  controller.dispatchPointerEvent(Action::Up, kInB);
  EXPECT_THAT(takeLog(), ElementsAre("click root"));
}

TEST_P(DonnerControllerEventsTest, ReleasedElementThatWasRemovedIsNotClicked) {
  record({"click"});
  element("b").addEventListener("mouseup",
                                [](DomEvent& event) { event.currentTarget()->remove(); });
  controller.dispatchPointerEvent(Action::Down, kInA);
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInB).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerEventsTest, ClickReportsTheLink) {
  controller.dispatchPointerEvent(Action::Down, kInB);
  const auto result = controller.dispatchPointerEvent(Action::Up, kInB);
  ASSERT_TRUE(result.clickedLink.has_value());
  EXPECT_THAT(result.clickedLink->linkElement, Eq(element("link")));
  EXPECT_THAT(result.clickedLink->href, Eq("#a"));

  // The click goes to the common ancestor, which is not in the link.
  controller.dispatchPointerEvent(Action::Down, kInA);
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInB).clickedLink, Eq(std::nullopt));
}

/// Tests with a text that has a span and a link, and an instance of the text 100 units below it.
class DonnerControllerTextEventsTest : public DonnerControllerEventsTest {
protected:
  void SetUp() override {
    DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
    document = ParseDocument(R"(
      <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 400 200">
        <text id="text" x="20" y="40" font-size="20"
          >ab<tspan id="span">cd</tspan><a id="link" href="#x">ef</a></text>
        <use id="use" href="#text" y="100"/>
      </svg>)");
    DonnerControllerEventsTest::SetUp();
    controller = DonnerController(document);
  }

  /// A point on the first character of the text in an element.
  Vector2d pointIn(std::string_view id) {
    const auto start = element(id).cast<SVGTextContentElement>().getStartPositionOfChar(0);
    EXPECT_TRUE(start.has_value()) << id;
    return start ? *start + Vector2d(4, -4) : Vector2d();
  }

  DonnerController::PointerEventResult click(const Vector2d& point) {
    controller.dispatchPointerEvent(Action::Down, point);
    return controller.dispatchPointerEvent(Action::Up, point);
  }
};

TEST_P(DonnerControllerTextEventsTest, EventsGoToTheElementOfTheCharacter) {
  record({"click", "pointerover"});
  click(pointIn("text"));
  EXPECT_THAT(takeLog(), ElementsAre("pointerover text", "click text"));
  click(pointIn("span"));
  EXPECT_THAT(takeLog(), ElementsAre("pointerover span", "click span"));

  // The click goes to the nearest ancestor of both elements.
  controller.dispatchPointerEvent(Action::Down, pointIn("span"));
  controller.dispatchPointerEvent(Action::Up, pointIn("link"));
  EXPECT_THAT(takeLog(), ElementsAre("pointerover link", "click text"));
}

/// @test The target of an earlier frame is a whole text. Its events still go to the element of the
/// character, as long as the text is there.
TEST_P(DonnerControllerTextEventsTest, EventsForAnEarlierFrameGoToTheElementOfTheCharacter) {
  const auto frame = controller.captureHitTest();
  const Vector2d span = pointIn("span");
  const Vector2d link = pointIn("link");
  const auto clickAt = [&](const Vector2d& point) {
    controller.dispatchPointerEvent(Action::Down, point, Input(), frame->pointerTargetAt(point));
    return controller.dispatchPointerEvent(Action::Up, point, Input(),
                                           frame->pointerTargetAt(point));
  };
  EXPECT_THAT(clickAt(span).clicked, Optional(element("span")));
  EXPECT_THAT(clickAt(link).clickedLink.has_value(), Eq(true));

  std::vector<std::string> targets;
  element("span").addEventListener(
      "click", [&](DomEvent& event) { targets.push_back(NameOf(event.target())); });
  EXPECT_THAT(clickAt(span + Vector2d(0, 100)).clicked, Optional(element("use")));
  EXPECT_THAT(targets, ElementsAre("span"));

  element("text").setAttribute("transform", "translate(0 50)");
  EXPECT_THAT(clickAt(span).clicked, Optional(element("text")));
}

TEST_P(DonnerControllerTextEventsTest, ClickReportsTheLinkInsideTheText) {
  EXPECT_THAT(click(pointIn("span")).clickedLink, Eq(std::nullopt));
  const auto result = click(pointIn("link"));
  EXPECT_THAT(result.clicked, Optional(element("link")));
  ASSERT_TRUE(result.clickedLink.has_value());
  EXPECT_THAT(result.clickedLink->linkElement, Eq(element("link")));
  EXPECT_THAT(result.clickedLink->hitElement, Eq(element("text")));
  EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
}

TEST_P(DonnerControllerTextEventsTest, InstanceSendsEventsThroughTheElementOfTheCharacter) {
  const Vector2d kInstance(0, 100);
  for (const std::string_view id : {"text", "span", "link"}) {
    element(id).addEventListener("click", [this](DomEvent& event) {
      log.push_back(NameOf(event.currentTarget()) + " target " + NameOf(event.target()));
    });
  }
  click(pointIn("span") + kInstance);
  EXPECT_THAT(takeLog(), ElementsAre("span target span", "text target span"));
  const auto result = click(pointIn("link") + kInstance);
  EXPECT_THAT(result.clicked, Optional(element("use")));
  ASSERT_TRUE(result.clickedLink.has_value());
  EXPECT_THAT(result.clickedLink->linkElement, Eq(element("link")));
  EXPECT_THAT(result.clickedLink->hitElement, Eq(element("use")));
}

TEST_P(DonnerControllerEventsTest, ListenerForClickCanChangeTheLink) {
  const auto click = [this] {
    controller.dispatchPointerEvent(Action::Down, kInB);
    return controller.dispatchPointerEvent(Action::Up, kInB).clickedLink;
  };
  element("link").addEventListener(
      "click", [this](DomEvent&) { element("link").setAttribute("href", "#c"); }, {.once = true});
  const auto changed = click();
  ASSERT_TRUE(changed.has_value());
  EXPECT_THAT(changed->href, Eq("#c"));

  element("link").addEventListener(
      "click", [this](DomEvent&) { element("link").removeAttribute("href"); }, {.once = true});
  EXPECT_THAT(click(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, ListenerForClickThatRemovesTheTargetKeepsTheLink) {
  const SVGElement link = element("link");
  element("b").addEventListener("click", [this](DomEvent&) { element("b").remove(); });
  controller.dispatchPointerEvent(Action::Down, kInB);
  const auto result = controller.dispatchPointerEvent(Action::Up, kInB);
  ASSERT_TRUE(result.clickedLink.has_value());
  EXPECT_THAT(result.clickedLink->linkElement, Eq(link));
}

TEST_P(DonnerControllerEventsTest, OtherButtonsSendAuxclick) {
  record({"click", "auxclick"});
  Input right;
  right.button = 2;
  controller.dispatchPointerEvent(Action::Down, kInA, right);
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kInA, right).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), ElementsAre("auxclick a"));
}

TEST_P(DonnerControllerEventsTest, UnknownButtonSendsNothing) {
  record({"pointerover", "pointerdown", "mousedown"});
  for (const int button : {-1, 5}) {
    Input input;
    input.button = button;
    EXPECT_THAT(controller.dispatchPointerEvent(Action::Down, kInA, input).target,
                Eq(std::nullopt));
  }
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerEventsTest, SecondButtonIsAMoveOfThePointer) {
  std::vector<std::string> events;
  for (const std::string_view type :
       {"pointerdown", "pointermove", "pointerup", "mousedown", "mouseup"}) {
    document.addEventListener(type, [&](DomEvent& event) {
      events.push_back(std::string(event.type()) + " " + std::to_string(event.pointer()->button) +
                       " " + std::to_string(event.pointer()->buttons));
    });
  }
  Input right;
  right.button = 2;

  controller.dispatchPointerEvent(Action::Down, kInA);
  controller.dispatchPointerEvent(Action::Down, kInA, right);
  controller.dispatchPointerEvent(Action::Up, kInA);
  controller.dispatchPointerEvent(Action::Up, kInA, right);

  EXPECT_THAT(events,
              ElementsAre("pointerdown 0 1", "mousedown 0 1", "pointermove 2 3", "mousedown 2 3",
                          "pointermove 0 2", "mouseup 0 2", "pointerup 2 0", "mouseup 2 0"));
}

TEST_P(DonnerControllerEventsTest, MovesHaveNoButtonAndClicksHaveACount) {
  std::vector<std::string> events;
  for (const std::string_view type :
       {"pointermove", "mousemove", "pointerdown", "mousedown", "pointerup", "mouseup", "click"}) {
    document.addEventListener(type, [&](DomEvent& event) {
      events.push_back(std::string(event.type()) + " " + std::to_string(event.pointer()->button) +
                       " " + std::to_string(event.pointer()->detail));
    });
  }
  Input second;
  second.clickCount = 2;

  controller.dispatchPointerEvent(Action::Move, kInA, second);
  controller.dispatchPointerEvent(Action::Down, kInA, second);
  controller.dispatchPointerEvent(Action::Up, kInA, second);

  EXPECT_THAT(events, ElementsAre("pointermove -1 0", "mousemove 0 0", "pointerdown 0 0",
                                  "mousedown 0 2", "pointerup 0 0", "mouseup 0 2", "click 0 2"));
}

TEST_P(DonnerControllerEventsTest, PreventedPointerdownPreventsMouseEventsButNotTheClick) {
  record({"mouseover", "mousedown", "mousemove", "mouseup", "click"});
  const ListenerHandle listener =
      document.addEventListener("pointerdown", [](DomEvent& event) { event.preventDefault(); });

  EXPECT_TRUE(controller.dispatchPointerEvent(Action::Down, kInA).defaultPrevented);
  controller.dispatchPointerEvent(Action::Move, kInA);
  controller.dispatchPointerEvent(Action::Up, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("mouseover a", "click a"));

  document.removeEventListener(listener);
  controller.dispatchPointerEvent(Action::Move, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("mousemove a"));
}

TEST_P(DonnerControllerEventsTest, PreventedMousedownKeepsTheFocus) {
  document.addEventListener("mousedown", [](DomEvent& event) { event.preventDefault(); });
  EXPECT_TRUE(controller.dispatchPointerEvent(Action::Down, kInC).defaultPrevented);
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

/// The focus is a default action of mousedown, which pointerdown stands for.
TEST_P(DonnerControllerEventsTest, PreventedPointerdownKeepsTheFocus) {
  controller.focus(element("link"));
  document.addEventListener("pointerdown", [](DomEvent& event) { event.preventDefault(); });
  Input right;
  right.button = 2;
  for (const Vector2d& point : {kInA, kInC}) {
    SCOPED_TRACE(point);
    controller.dispatchPointerEvent(Action::Down, point);
    EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
    // This is a move of the pointer, but mousedown is still prevented.
    controller.dispatchPointerEvent(Action::Down, point, right);
    EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
    controller.dispatchPointerEvent(Action::Up, point, right);
    controller.dispatchPointerEvent(Action::Up, point);
  }
}

TEST_P(DonnerControllerEventsTest, PreventedClickIsReported) {
  element("link").addEventListener("click", [](DomEvent& event) { event.preventDefault(); });
  controller.dispatchPointerEvent(Action::Down, kInB);
  const auto result = controller.dispatchPointerEvent(Action::Up, kInB);
  EXPECT_THAT(result.clicked, Eq(std::nullopt));
  EXPECT_THAT(result.clickedLink, Eq(std::nullopt));
  EXPECT_TRUE(result.defaultPrevented);
}

TEST_P(DonnerControllerEventsTest, TouchLeavesBeforeTheClick) {
  record({"pointerdown", "pointerup", "click", "pointerout"});
  Input touch;
  touch.pointerId = 7;
  touch.pointerType = "touch";
  controller.dispatchPointerEvent(Action::Down, kInA, touch);
  controller.dispatchPointerEvent(Action::Up, kInA, touch);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown a", "pointerup a", "pointerout a", "click a"));
}

TEST_P(DonnerControllerEventsTest, SecondFingerSendsNoMouseEvents) {
  record({"pointerdown", "mousedown", "mouseover", "click"});
  Input second;
  second.pointerId = 8;
  second.pointerType = "touch";
  second.isPrimary = false;
  controller.dispatchPointerEvent(Action::Down, kInA, second);
  controller.dispatchPointerEvent(Action::Up, kInA, second);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown a"));
}

TEST_P(DonnerControllerEventsTest, CancelSendsPointercancel) {
  record({"pointercancel", "pointerup", "pointerleave"});
  controller.dispatchPointerEvent(Action::Down, kInC);
  controller.dispatchPointerEvent(Action::Cancel, kInC);
  EXPECT_THAT(takeLog(), ElementsAre("pointercancel c", "pointerleave c", "pointerleave root"));
}

/// The pointer then counts as being in the nearest ancestor that is left.
TEST_P(DonnerControllerEventsTest, MoveFromARemovedElement) {
  record({"mouseout", "mouseleave", "mouseover", "mouseenter"});
  controller.dispatchPointerEvent(Action::Move, kInA);
  element("a").remove();
  takeLog();

  controller.dispatchPointerEvent(Action::Move, kInB);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout g", "mouseover b", "mouseenter link", "mouseenter b"));

  controller.dispatchPointerEvent(Action::Move, kInC);
  element("c").remove();
  takeLog();

  controller.dispatchPointerEvent(Action::Move, kInC);
  EXPECT_THAT(takeLog(), ElementsAre("mouseover root"));
}

/// The pointer stays in the element, but not in what is around it.
TEST_P(DonnerControllerEventsTest, MoveAfterTheElementGotAnotherParent) {
  controller.dispatchPointerEvent(Action::Move, kInA);
  record({"mouseout", "mouseleave", "mouseover", "mouseenter"});
  EXPECT_THAT(element("link").appendChild(element("a")).has_value(), Eq(true));
  controller.dispatchPointerEvent(Action::Move, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("mouseenter link"));

  EXPECT_THAT(element("root").appendChild(element("a")).has_value(), Eq(true));
  controller.dispatchPointerEvent(Action::Move, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("mouseleave link", "mouseleave g"));

  controller.dispatchPointerEvent(Action::Move, kInA);
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerEventsTest, ListenerForMouseoutCanRemoveTheNextElement) {
  controller.dispatchPointerEvent(Action::Move, kInA);
  record({"mouseover", "mouseenter", "mousemove"});
  element("a").addEventListener("mouseout", [this](DomEvent&) { element("b").remove(); });
  controller.dispatchPointerEvent(Action::Move, kInB);
  EXPECT_THAT(takeLog(), ElementsAre("mouseover link", "mouseenter link", "mousemove link"));
}

TEST_P(DonnerControllerEventsTest, LeaveAfterTheElementWasRemoved) {
  record({"mouseout", "mouseleave", "pointercancel", "pointerout", "pointerleave"});
  controller.dispatchPointerEvent(Action::Move, kInA);
  element("a").remove();
  controller.dispatchPointerEvent(Action::Leave, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("pointerout g", "pointerleave g", "pointerleave root",
                                     "mouseout g", "mouseleave g", "mouseleave root"));

  controller.dispatchPointerEvent(Action::Down, kInB);
  element("b").remove();
  controller.dispatchPointerEvent(Action::Cancel, kInB);
  EXPECT_THAT(takeLog(), ElementsAre("pointercancel link", "pointerout link", "pointerleave link",
                                     "pointerleave g", "pointerleave root", "mouseout link",
                                     "mouseleave link", "mouseleave g", "mouseleave root"));
}

/// Later events of the same action go to the nearest ancestor that is left.
TEST_P(DonnerControllerEventsTest, ListenerCanRemoveTheTarget) {
  record({"pointerdown", "mousedown", "click", "dblclick"});
  element("a").addEventListener("pointerdown",
                                [](DomEvent& event) { event.currentTarget()->remove(); });
  controller.dispatchPointerEvent(Action::Down, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown a", "mousedown g"));
  controller.dispatchPointerEvent(Action::Up, kInA);
  EXPECT_THAT(takeLog(), IsEmpty());

  element("b").addEventListener("click", [](DomEvent& event) { event.currentTarget()->remove(); });
  Input second;
  second.clickCount = 2;
  controller.dispatchPointerEvent(Action::Down, kInB, second);
  controller.dispatchPointerEvent(Action::Up, kInB, second);
  EXPECT_THAT(takeLog(), ElementsAre("pointerdown b", "mousedown b", "click b", "dblclick link"));
}

TEST_P(DonnerControllerEventsTest, ListenerCanSendPointerEvents) {
  record({"mousedown", "mouseup", "click"});
  element("a").addEventListener(
      "mousedown", [this](DomEvent&) { controller.dispatchPointerEvent(Action::Leave, kInA); },
      {.once = true});
  controller.dispatchPointerEvent(Action::Down, kInA);
  controller.dispatchPointerEvent(Action::Up, kInA);
  EXPECT_THAT(takeLog(), ElementsAre("mousedown a", "mouseup a"));
}

TEST_P(DonnerControllerEventsTest, EventHasBothPositionsAndTheKeys) {
  document.setCanvasSize(200, 200);
  std::optional<DomPointerData> pointer;
  document.addEventListener("mousemove", [&](DomEvent& event) { pointer = event.pointer(); });
  Input input;
  input.shiftKey = true;

  controller.dispatchPointerEvent(Action::Move, kInA, input);

  ASSERT_TRUE(pointer.has_value());
  EXPECT_THAT(pointer->documentPosition, Eq(kInA));
  EXPECT_THAT(pointer->clientPosition, Vector2Near(20, 20));
  EXPECT_TRUE(pointer->shiftKey);
  EXPECT_FALSE(pointer->ctrlKey);
}

TEST_P(DonnerControllerEventsTest, WheelCanBePrevented) {
  EXPECT_TRUE(controller.dispatchWheelEvent(kInA, {0, 12}, Input()));

  std::optional<Vector2d> delta;
  element("a").addEventListener("wheel", [&](DomEvent& event) {
    delta = event.pointer()->delta;
    event.preventDefault();
  });
  EXPECT_FALSE(controller.dispatchWheelEvent(kInA, {0, 12}, Input()));
  EXPECT_THAT(delta, Optional(Vector2d(0, 12)));
}

TEST_P(DonnerControllerEventsTest, FocusMovesInTheOrderOfTheSpecification) {
  record({"focus", "focusin", "blur", "focusout"});

  EXPECT_TRUE(controller.focus(element("c")));
  EXPECT_THAT(takeLog(), ElementsAre("focus c", "focusin c"));

  EXPECT_TRUE(controller.focus(element("link")));
  EXPECT_THAT(takeLog(), ElementsAre("blur c", "focusout c", "focus link", "focusin link"));

  EXPECT_TRUE(controller.focus(element("link")));
  EXPECT_THAT(takeLog(), IsEmpty());

  EXPECT_FALSE(controller.focus(element("a")));
  EXPECT_THAT(controller.focusedElement(), Optional(element("link")));

  controller.blur();
  EXPECT_THAT(takeLog(), ElementsAre("blur link", "focusout link"));
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, OnlyFocusinAndFocusoutBubble) {
  std::vector<std::string> bubbled;
  for (const std::string_view type : {"focus", "focusin", "blur", "focusout"}) {
    document.addEventListener(type, [&](DomEvent& event) { bubbled.emplace_back(event.type()); });
  }
  controller.focus(element("c"));
  controller.blur();
  EXPECT_THAT(bubbled, ElementsAre("focusin", "focusout"));
}

TEST_P(DonnerControllerEventsTest, PressMovesTheFocusToAnAncestorOrTakesItAway) {
  controller.dispatchPointerEvent(Action::Down, kInB);
  EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
  controller.dispatchPointerEvent(Action::Down, kInA);
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, ListenerForMousedownCanMoveTheTargetToAnotherAncestor) {
  element("g").setAttribute("tabindex", "0");
  element("a").addEventListener("mousedown", [this](DomEvent&) {
    EXPECT_THAT(element("link").appendChild(element("a")).has_value(), Eq(true));
  });
  controller.dispatchPointerEvent(Action::Down, kInA);
  EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
}

TEST_P(DonnerControllerEventsTest, ListenerForBlurCanMoveTheFocus) {
  controller.focus(element("c"));
  record({"focus", "focusin", "blur", "focusout"});
  element("c").addEventListener("blur", [this](DomEvent&) { controller.focus(element("root")); });

  EXPECT_FALSE(controller.focus(element("link")));

  EXPECT_THAT(takeLog(), ElementsAre("blur c", "focus root", "focusin root", "focusout c"));
  EXPECT_THAT(controller.focusedElement(), Optional(element("root")));
}

TEST_P(DonnerControllerEventsTest, ListenerForFocusCanMoveTheFocus) {
  record({"focus", "focusin", "blur", "focusout"});
  element("link").addEventListener("focus",
                                   [this](DomEvent&) { controller.focus(element("root")); });

  EXPECT_FALSE(controller.focus(element("link")));

  EXPECT_THAT(takeLog(), ElementsAre("focus link", "blur link", "focusout link", "focus root",
                                     "focusin root"));
  EXPECT_THAT(controller.focusedElement(), Optional(element("root")));
}

TEST_P(DonnerControllerEventsTest, ListenerForBlurCanRemoveTheNextElement) {
  controller.focus(element("c"));
  record({"focus", "focusin", "blur", "focusout"});
  element("c").addEventListener("blur", [this](DomEvent&) { element("link").remove(); });

  EXPECT_FALSE(controller.focus(element("link")));

  EXPECT_THAT(takeLog(), ElementsAre("blur c", "focusout c"));
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, ListenerForBlurCanMakeTheNextElementNotFocusable) {
  controller.focus(element("c"));
  record({"focus", "focusin"});
  element("c").addEventListener("blur",
                                [this](DomEvent&) { element("link").removeAttribute("href"); });

  EXPECT_FALSE(controller.focus(element("link")));

  EXPECT_THAT(takeLog(), IsEmpty());
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

/// The element that the listener gave the focus to lost it again when it was removed.
TEST_P(DonnerControllerEventsTest, ListenerForBlurCanRemoveTheElementItFocused) {
  controller.focus(element("c"));
  element("c").addEventListener("blur", [this](DomEvent&) {
    controller.focus(element("link"));
    element("link").remove();
  });

  EXPECT_TRUE(controller.focus(element("root")));
  EXPECT_THAT(controller.focusedElement(), Optional(element("root")));
}

TEST_P(DonnerControllerEventsTest, RemovedElementLosesTheFocus) {
  controller.focus(element("c"));
  element("c").remove();
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, BlurAlsoAppliesToARemovedElement) {
  SVGElement c = element("c");
  controller.focus(c);
  c.remove();
  controller.blur();
  element("root").appendChild(c);
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, ElementDoesNotGetTheFocusBackWhenItIsInsertedAgain) {
  record({"focus", "focusin", "blur", "focusout"});
  for (const std::string_view id : {"g", "link"}) {
    SCOPED_TRACE(id);
    ASSERT_THAT(controller.focus(element("link")), Eq(true));
    EXPECT_THAT(takeLog(), ElementsAre("focus link", "focusin link"));
    SVGElement removed = element(id);
    removed.remove();
    EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
    EXPECT_THAT(element("root").appendChild(removed).has_value(), Eq(true));
    EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
    EXPECT_THAT(takeLog(), IsEmpty());
  }
}

/// Moving an element removes it and inserts it again.
TEST_P(DonnerControllerEventsTest, MovedElementLosesTheFocus) {
  ASSERT_THAT(controller.focus(element("link")), Eq(true));
  EXPECT_THAT(element("root").appendChild(element("g")).has_value(), Eq(true));
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));

  ASSERT_THAT(controller.focus(element("link")), Eq(true));
  EXPECT_THAT(element("g").replaceChild(element("c"), element("a")).has_value(), Eq(true));
  EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
  EXPECT_THAT(element("root").replaceChild(element("link"), element("use")).has_value(), Eq(true));
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, ElementThatIsFreedLosesTheFocus) {
  const std::size_t before = document.elementCount();
  ASSERT_THAT(controller.focus(element("c")), Eq(true));
  element("c").remove();
  ASSERT_THAT(document.elementCount(), Eq(before - 1));
  record({"focus", "focusin", "blur", "focusout"});

  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
  EXPECT_THAT(controller.focus(element("link")), Eq(true));
  EXPECT_THAT(takeLog(), ElementsAre("focus link", "focusin link"));
}

TEST_P(DonnerControllerEventsTest, ControllersOfOneDocumentShareTheFocus) {
  DonnerController other(document);
  ASSERT_THAT(controller.focus(element("c")), Eq(true));
  record({"focus", "focusin", "blur", "focusout"});

  EXPECT_THAT(other.focusedElement(), Optional(element("c")));
  other.dispatchPointerEvent(Action::Down, kInB);
  EXPECT_THAT(controller.focusedElement(), Optional(element("link")));
  EXPECT_THAT(takeLog(), ElementsAre("blur c", "focusout c", "focus link", "focusin link"));

  controller.blur();
  EXPECT_THAT(other.focusedElement(), Eq(std::nullopt));
}

/// All events that one call of the controller sends belong to the same input. A call of the
/// controller from a listener belongs to the input that called the listener.
TEST_P(DonnerControllerEventsTest, FocusEventsBelongToTheInputThatMovesTheFocus) {
  controller.focus(element("c"));
  std::vector<DomEvent::EndFlag> inputs;
  for (const std::string_view type : {"mousedown", "blur", "focusout", "focus", "focusin"}) {
    document.addEventListener(type,
                              [&](DomEvent& event) {
                                EXPECT_THAT(event.input()->load(), Eq(false));
                                inputs.push_back(event.input());
                              },
                              {.capture = true});
  }
  controller.dispatchPointerEvent(Action::Down, kInB);
  ASSERT_THAT(inputs, testing::SizeIs(5));
  EXPECT_THAT(inputs, testing::Each(inputs.front()));
  EXPECT_THAT(inputs.front()->load(), Eq(true));

  controller.focus(element("c"));
  ASSERT_THAT(inputs, testing::SizeIs(9));
  EXPECT_THAT(std::vector(inputs.begin() + 5, inputs.end()), testing::Each(inputs.back()));
  EXPECT_THAT(inputs.back(), testing::Ne(inputs.front()));
}

/// An element does not know which input called the listener.
TEST_P(DonnerControllerEventsTest, FocusOfAnElementFromAListenerIsANewInput) {
  std::vector<std::pair<std::string, DomEvent::EndFlag>> inputs;
  for (const std::string_view type : {"mousedown", "focus", "focusin", "blur", "focusout"}) {
    document.addEventListener(type,
                              [&](DomEvent& event) {
                                EXPECT_THAT(event.input()->load(), Eq(false));
                                inputs.emplace_back(std::string(event.type()), event.input());
                              },
                              {.capture = true});
  }
  element("a").addEventListener("mousedown", [this, &inputs](DomEvent&) {
    element("c").focus();
    EXPECT_THAT(inputs.back().second->load(), Eq(true));
  });
  controller.dispatchPointerEvent(Action::Down, kInA);

  ASSERT_THAT(inputs,
              ElementsAre(testing::Key("mousedown"), testing::Key("focus"), testing::Key("focusin"),
                          testing::Key("blur"), testing::Key("focusout")));
  EXPECT_THAT(inputs[1].second, testing::Ne(inputs[0].second));
  EXPECT_THAT(inputs[2].second, Eq(inputs[1].second));
  EXPECT_THAT(inputs[3].second, Eq(inputs[0].second));
  EXPECT_THAT(inputs[4].second, Eq(inputs[0].second));
}

TEST_P(DonnerControllerEventsTest, ElementTakesAndLosesTheFocusOfTheDocument) {
  EXPECT_THAT(document.activeElement(), Eq(element("root")));
  record({"focus", "focusin", "blur", "focusout"});

  element("c").focus();
  EXPECT_THAT(takeLog(), ElementsAre("focus c", "focusin c"));
  EXPECT_THAT(document.activeElement(), Eq(element("c")));
  EXPECT_THAT(controller.focusedElement(), Optional(element("c")));

  element("a").focus();
  element("link").blur();
  element("c").focus();
  EXPECT_THAT(takeLog(), IsEmpty());
  EXPECT_THAT(document.activeElement(), Eq(element("c")));

  element("c").blur();
  EXPECT_THAT(takeLog(), ElementsAre("blur c", "focusout c"));
  EXPECT_THAT(document.activeElement(), Eq(element("root")));
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, ElementOutsideOfTheDocumentCannotTakeTheFocus) {
  record({"focus", "focusin", "blur", "focusout"});
  SVGElement c = element("c");
  c.remove();
  c.focus();
  EXPECT_THAT(document.activeElement(), Eq(element("root")));
  EXPECT_THAT(takeLog(), IsEmpty());
}

/// The listener releases the handle that the call was made on.
TEST_P(DonnerControllerEventsTest, HandleCanGoAwayWhileTheElementTakesTheFocus) {
  record({"focus", "focusin", "blur", "focusout"});
  std::optional<SVGElement> c = element("c");
  c->addEventListener("focus", [&c](DomEvent&) { c.reset(); }, {.once = true});
  c->focus();
  EXPECT_THAT(c, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), ElementsAre("focus c", "focusin c"));

  c = element("c");
  c->addEventListener("blur", [&c](DomEvent&) { c.reset(); });
  c->blur();
  EXPECT_THAT(c, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), ElementsAre("blur c", "focusout c"));
}

TEST_P(DonnerControllerEventsTest, ListenerForFocusCanRemoveTheElement) {
  record({"focus", "focusin"});
  SVGElement c = element("c");
  c.addEventListener("focus", [&c](DomEvent&) { c.remove(); });
  EXPECT_FALSE(controller.focus(c));
  EXPECT_THAT(takeLog(), ElementsAre("focus c"));
}

/// The IDs say whether the element is rendered. An element that is only invisible, has no size or
/// has no path for its text is.
constexpr std::string_view kDocumentWithHiddenElements = R"(
  <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 100 100">
    <rect id="first" width="10" height="10" tabindex="0"/>
    <rect id="invisible" width="10" height="10" tabindex="0" visibility="hidden"/>
    <g id="empty-group" tabindex="0"/>
    <a id="link-around-nothing" href="#"><rect display="none"/></a>
    <switch><g id="selected" tabindex="0"/><g id="not-selected" tabindex="0"/></switch>
    <text id="text" tabindex="0">
      <tspan id="span" tabindex="0">a<a id="link-in-span" href="#">b</a></tspan>
      <tspan id="hidden-span" tabindex="0" display="none"><a id="in-hidden-span" href="#">c</a></tspan>
    </text>
    <path id="path" d="M 0 50 h 90"/>
    <text>
      <textPath id="text-path" tabindex="0" href="#path">e<a id="link-on-path" href="#">f</a></textPath>
      <textPath id="without-path" tabindex="0" href="#none">g<a id="link-without-path" href="#"/></textPath>
      <tspan><textPath id="path-in-span" tabindex="0" href="#path">h</textPath></tspan>
      <g id="group-in-text" tabindex="0"/>
    </text>
    <svg id="nested" tabindex="0"/>
    <svg width="0" height="0"><rect id="in-empty" tabindex="0"/></svg>
    <svg viewBox="0 0 0 0"><rect id="in-empty-view-box" tabindex="0"/></svg>
    <foreignObject id="foreign" tabindex="0"><g id="in-foreign" tabindex="0"/></foreignObject>
    <rect><a id="in-shape" href="#"/></rect>
    <use id="use" tabindex="0" href="#in-defs"/>
    <rect id="no-display" tabindex="0" display="none"/>
    <g display="none">
      <rect id="in-hidden-group" tabindex="0"/>
      <text><a id="in-hidden-text" href="#">d</a></text>
    </g>
    <defs id="defs" tabindex="0"><rect id="in-defs" width="10" height="10" tabindex="0"/></defs>
    <symbol id="symbol" tabindex="0"><rect id="in-symbol" tabindex="0"/></symbol>
    <pattern id="pattern" tabindex="0"/>
    <g id="other-extension" tabindex="0" requiredExtensions="http://example.com/none"/>
    <tspan id="span-outside-text" tabindex="0">e</tspan>
    <use href="#symbol"/>
  </svg>)";

// SPEC: SVG 2, section 15.7 (Focus): a non-rendered element can never receive focus, but an element
// that is not visible may still be rendered.
TEST_P(DonnerControllerEventsTest, OnlyRenderedElementsCanTakeTheFocus) {
  document = ParseDocument(kDocumentWithHiddenElements);
  document.setThreadingMode(GetParam());
  controller = DonnerController(document);

  for (const std::string_view id :
       {"invisible", "empty-group", "link-around-nothing", "selected", "text", "span",
        "link-in-span", "text-path", "link-on-path", "without-path", "link-without-path", "nested",
        "in-empty", "in-empty-view-box", "foreign", "use", "root"}) {
    EXPECT_THAT(controller.focus(element(id)), Eq(true)) << id;
    EXPECT_THAT(controller.focusedElement(), Optional(element(id)));
  }

  controller.focus(element("first"));
  record({"focus", "focusin", "blur", "focusout"});
  for (const std::string_view id :
       {"no-display", "in-hidden-group", "in-hidden-text", "hidden-span", "in-hidden-span",
        "path-in-span", "group-in-text", "in-foreign", "in-shape", "not-selected", "defs",
        "in-defs", "symbol", "in-symbol", "pattern", "other-extension", "span-outside-text"}) {
    EXPECT_THAT(controller.focus(element(id)), Eq(false)) << id;
    EXPECT_THAT(controller.focusedElement(), Optional(element("first"))) << id;
  }
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerEventsTest, ElementThatIsShownAgainCanTakeTheFocus) {
  element("g").setAttribute("display", "none");
  EXPECT_THAT(controller.focus(element("link")), Eq(false));
  element("g").removeAttribute("display");
  EXPECT_THAT(controller.focus(element("link")), Eq(true));
}

TEST_P(DonnerControllerEventsTest, PressSkipsAnElementThatAListenerHides) {
  element("a").setAttribute("tabindex", "0");
  element("g").setAttribute("tabindex", "0");
  element("a").addEventListener(
      "mousedown", [this](DomEvent&) { element("a").setAttribute("display", "none"); });

  controller.dispatchPointerEvent(Action::Down, kInA);

  EXPECT_THAT(controller.focusedElement(), Optional(element("g")));
}

TEST_P(DonnerControllerEventsTest, ListenerForBlurCanHideTheNextElement) {
  controller.focus(element("c"));
  record({"focus", "focusin"});
  element("c").addEventListener(
      "blur", [this](DomEvent&) { element("g").setAttribute("display", "none"); });

  EXPECT_THAT(controller.focus(element("link")), Eq(false));

  EXPECT_THAT(takeLog(), IsEmpty());
  EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
}

TEST_P(DonnerControllerEventsTest, DocumentInASecureModeTakesNoInput) {
  for (const ProcessingMode mode : {ProcessingMode::SecureAnimated, ProcessingMode::SecureStatic}) {
    SCOPED_TRACE(testing::PrintToString(static_cast<int>(mode)));
    SVGDocument::Settings settings;
    settings.processingMode = mode;
    ParseWarningSink warnings;
    ParseResult<SVGDocument> parsed =
        parser::SVGParser::ParseSVG(kDocument, warnings, {}, std::move(settings));
    ASSERT_THAT(parsed, NoParseError());
    document = std::move(parsed).result();
    document.setThreadingMode(GetParam());
    controller = DonnerController(document);
    record({"pointerover", "pointerdown", "mousedown", "click", "wheel", "focus"});

    controller.dispatchPointerEvent(Action::Down, kInB);
    const DonnerController::PointerEventResult result =
        controller.dispatchPointerEvent(Action::Up, kInB);
    EXPECT_THAT(result.target, Eq(std::nullopt));
    EXPECT_THAT(result.clicked, Eq(std::nullopt));
    EXPECT_THAT(result.clickedLink.has_value(), Eq(false));
    EXPECT_THAT(controller.dispatchWheelEvent(kInB, Vector2d(0, 10), Input()), Eq(true));
    EXPECT_THAT(controller.focus(element("c")), Eq(false));
    EXPECT_THAT(controller.focusedElement(), Eq(std::nullopt));
    EXPECT_THAT(takeLog(), IsEmpty());
  }
}

TEST_P(DonnerControllerEventsTest, ElementOfAnotherDocumentCannotTakeTheFocus) {
  SVGDocument other = ParseDocument(kDocument);
  EXPECT_FALSE(controller.focus(other.getElementById("c").value()));
}

/// Declarative animations wait for the same events as listeners.
TEST_P(DonnerControllerEventsTest, ClickStartsAnAnimation) {
  document = ParseDocument(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="a" width="20" height="20"/>
      <rect id="moved" y="50" width="20" height="20">
        <animate id="animation" attributeName="x" to="50" dur="1s" begin="a.click" fill="freeze"/>
      </rect>
    </svg>)");
  document.setThreadingMode(GetParam());
  controller = DonnerController(document);
  EXPECT_THAT(document.animationEvents(-1, 10).events, IsEmpty());

  controller.dispatchPointerEvent(Action::Down, kInA);
  controller.dispatchPointerEvent(Action::Up, kInA);

  EXPECT_THAT(document.animationEvents(-1, 10).events, testing::SizeIs(2));
}

/// An animation that starts at a click on the first group, and one for the second group.
class DonnerControllerAnimationPathTest : public DonnerControllerEventsTest {
protected:
  void SetUp() override {
    document = ParseDocument(R"(
      <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 100 100">
        <g id="before"><rect id="a" width="20" height="20"/></g>
        <g id="after"/>
        <rect y="50" width="20" height="20">
          <animate id="forBefore" attributeName="x" to="50" dur="1s" begin="before.click"/>
          <animate id="forAfter" attributeName="y" to="60" dur="1s" begin="after.click"/>
        </rect>
      </svg>)");
    document.setThreadingMode(GetParam());
    controller = DonnerController(document);
  }

  void click() {
    controller.dispatchPointerEvent(Action::Down, kInA);
    controller.dispatchPointerEvent(Action::Up, kInA);
  }

  /// Get the start time of an animation, or nullopt if it does not start.
  std::optional<double> startOf(std::string_view id) {
    const auto start = element(id).cast<SVGAnimationElement>().getStartTime();
    return start.has_value() ? std::make_optional(start.value()) : std::nullopt;
  }
};

TEST_P(DonnerControllerAnimationPathTest, ListenerThatMovesTheTargetKeepsThePath) {
  element("a").addEventListener("click", [this](DomEvent&) {
    EXPECT_THAT(element("after").appendChild(element("a")).has_value(), Eq(true));
  });
  click();
  EXPECT_THAT(startOf("forBefore"), Optional(0.0));
  EXPECT_THAT(startOf("forAfter"), Eq(std::nullopt));
}

TEST_P(DonnerControllerAnimationPathTest, ListenerThatRemovesTheTargetKeepsThePath) {
  element("a").addEventListener("click", [this](DomEvent&) { element("a").remove(); });
  click();
  EXPECT_THAT(startOf("forBefore"), Optional(0.0));
  EXPECT_THAT(startOf("forAfter"), Eq(std::nullopt));
}

/// An animation gets an event at an element like a listener without the capture option.
TEST_P(DonnerControllerAnimationPathTest, StopPropagationKeepsTheEventFromAnAnimation) {
  element("forAfter").setAttribute("begin", "a.click");
  element("a").addEventListener("click", [](DomEvent& event) { event.stopPropagation(); });
  click();
  EXPECT_THAT(startOf("forBefore"), Eq(std::nullopt));
  EXPECT_THAT(startOf("forAfter"), Optional(0.0));
}

TEST_P(DonnerControllerAnimationPathTest, StopPropagationOnTheWayDownKeepsTheEventAway) {
  element("root").addEventListener("click", [](DomEvent& event) { event.stopPropagation(); },
                                   {.capture = true});
  click();
  EXPECT_THAT(startOf("forBefore"), Eq(std::nullopt));
}

/// Only the listeners of an element keep an event from the animations that wait for it there.
TEST_P(DonnerControllerAnimationPathTest, PreventDefaultKeepsTheEventFromAnimationsOfTheElement) {
  element("forAfter").setAttribute("begin", "a.click");
  element("a").addEventListener("click", [](DomEvent& event) { event.preventDefault(); });
  click();
  EXPECT_THAT(startOf("forBefore"), Optional(0.0));
  EXPECT_THAT(startOf("forAfter"), Eq(std::nullopt));
}

TEST_P(DonnerControllerAnimationPathTest, PreventDefaultOnTheWayDownCountsToo) {
  element("before").addEventListener("click", [](DomEvent& event) { event.preventDefault(); },
                                     {.capture = true});
  click();
  EXPECT_THAT(startOf("forBefore"), Eq(std::nullopt));
}

TEST_P(DonnerControllerAnimationPathTest, DispatchEventStartsAnAnimation) {
  DomEvent event("click", {.bubbles = true});
  EXPECT_THAT(element("a").dispatchEvent(event).value(), Eq(true));
  EXPECT_THAT(startOf("forBefore"), Optional(0.0));
  EXPECT_THAT(startOf("forAfter"), Eq(std::nullopt));
}

TEST_P(DonnerControllerAnimationPathTest, EventThatDoesNotBubbleStartsOnlyAnimationsOfItsTarget) {
  element("forAfter").setAttribute("begin", "a.custom");
  element("forBefore").setAttribute("begin", "before.custom");
  DomEvent event("custom");
  EXPECT_THAT(element("a").dispatchEvent(event).value(), Eq(true));
  EXPECT_THAT(startOf("forBefore"), Eq(std::nullopt));
  EXPECT_THAT(startOf("forAfter"), Optional(0.0));
}

/// Nothing reads the new value before the event.
TEST_P(DonnerControllerAnimationPathTest, HostEventStartsAnAnimationWithANewBeginValue) {
  element("forAfter").setAttribute("begin", "a.custom");
  EXPECT_TRUE(document.dispatchAnimationEvent("custom", element("a")));
  EXPECT_THAT(startOf("forAfter"), Optional(0.0));
}

/// Nothing waits for the event until its listener runs.
TEST_P(DonnerControllerAnimationPathTest, ListenerCanMakeAnAnimationWaitForTheEvent) {
  element("forBefore").setAttribute("begin", "indefinite");
  element("forAfter").setAttribute("begin", "indefinite");
  element("a").addEventListener(
      "click", [this](DomEvent&) { element("forBefore").setAttribute("begin", "before.click"); });
  click();
  EXPECT_THAT(startOf("forBefore"), Optional(0.0));
}

/// The ID in `begin` has no element after the listener ran.
TEST_P(DonnerControllerAnimationPathTest, AnimationDoesNotStartAtARemovedElement) {
  element("forBefore").setAttribute("begin", "a.click");
  element("a").addEventListener("click", [this](DomEvent&) { element("a").remove(); });
  click();
  EXPECT_THAT(startOf("forBefore"), Eq(std::nullopt));
}

/// Two instances of a group that has two shapes, one of them in a link.
class DonnerControllerUseEventsTest : public DonnerControllerEventsTest {
protected:
  static constexpr std::string_view kUseDocument = R"(
    <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 100 100">
      <defs>
        <g id="pair">
          <rect id="left" width="10" height="10"/>
          <a id="inner" href="#inside"><rect id="right" x="10" width="10" height="10"/></a>
        </g>
        <rect id="other" width="20" height="10"/>
      </defs>
      <use id="first" href="#pair"/>
      <use id="second" href="#pair" y="50"/>
      <rect id="animated" x="80" width="5" height="5">
        <animate attributeName="x" to="50" dur="1s" begin="right.mouseenter"/>
      </rect>
    </svg>)";
  static inline const Vector2d kFirstLeft{5, 5};
  static inline const Vector2d kFirstRight{15, 5};
  static inline const Vector2d kSecondLeft{5, 55};

  void SetUp() override {
    document = ParseDocument(kUseDocument);
    document.setThreadingMode(GetParam());
    controller = DonnerController(document);
  }

  /// Write a line for each event at an element, with the target that its listener sees.
  void recordAt(std::string_view id, const std::vector<std::string_view>& types) {
    for (const std::string_view type : types) {
      element(id).addEventListener(type, [this](DomEvent& event) {
        log.push_back(std::string(event.type()) + " at " + NameOf(event.currentTarget()) + " for " +
                      NameOf(event.target()));
      });
    }
  }
};

TEST_P(DonnerControllerUseEventsTest, ListenersOfReferencedElementsRunForEachInstance) {
  for (const std::string_view id : {"left", "pair", "first", "second", "root"}) {
    recordAt(id, {"mousedown"});
  }

  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(takeLog(),
              ElementsAre("mousedown at left for left", "mousedown at pair for left",
                          "mousedown at first for first", "mousedown at root for first"));

  controller.dispatchPointerEvent(Action::Down, kSecondLeft);
  EXPECT_THAT(takeLog(),
              ElementsAre("mousedown at left for left", "mousedown at pair for left",
                          "mousedown at second for second", "mousedown at root for second"));
}

TEST_P(DonnerControllerUseEventsTest, ListenerCanAddAListenerInTheInstance) {
  element("root").addEventListener(
      "mousedown", [this](DomEvent&) { recordAt("left", {"mousedown"}); }, {.capture = true});
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(takeLog(), ElementsAre("mousedown at left for left"));
}

TEST_P(DonnerControllerUseEventsTest, ListenerInAnInstanceCanAddAListenerOutside) {
  element("left").addEventListener("mousedown",
                                   [this](DomEvent&) { recordAt("root", {"mousedown"}); });
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(takeLog(), ElementsAre("mousedown at root for first"));
}

TEST_P(DonnerControllerUseEventsTest, ListenerInAnInstanceCanStopTheEvent) {
  recordAt("first", {"mousedown"});
  element("pair").addEventListener("mousedown", [](DomEvent& event) { event.stopPropagation(); });
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerUseEventsTest, MoveInsideAnInstanceIsNotVisibleOutside) {
  const std::vector<std::string_view> types = {"mouseover", "mouseout", "mouseenter", "mouseleave"};
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  for (const std::string_view id : {"left", "right", "inner", "pair", "first", "root"}) {
    recordAt(id, types);
  }

  controller.dispatchPointerEvent(Action::Move, kFirstRight);

  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at left for left", "mouseout at pair for left",
                          "mouseleave at left for left", "mouseover at right for right",
                          "mouseover at inner for right", "mouseover at pair for right",
                          "mouseenter at inner for inner", "mouseenter at right for right"));
}

/// An element that was not entered when the pointer was in its new content is entered later.
TEST_P(DonnerControllerUseEventsTest, MoveAfterTheShapeMovedEntersItsNewParent) {
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  EXPECT_THAT(element("inner").appendChild(element("left")).has_value(), Eq(true));
  for (const std::string_view id : {"left", "right", "inner", "pair", "first"}) {
    recordAt(id, {"mouseenter", "mouseleave"});
  }
  controller.dispatchPointerEvent(Action::Move, kFirstRight);
  EXPECT_THAT(takeLog(), ElementsAre("mouseleave at left for left", "mouseenter at inner for inner",
                                     "mouseenter at right for right"));
}

TEST_P(DonnerControllerUseEventsTest, MoveAfterTheShapeGotAnotherParent) {
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  for (const std::string_view id : {"left", "inner", "pair", "first", "root"}) {
    recordAt(id, {"mouseover", "mouseout", "mouseenter", "mouseleave"});
  }
  EXPECT_THAT(element("inner").appendChild(element("left")).has_value(), Eq(true));
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  EXPECT_THAT(takeLog(), ElementsAre("mouseenter at inner for inner"));

  EXPECT_THAT(element("pair").appendChild(element("left")).has_value(), Eq(true));
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  EXPECT_THAT(takeLog(), ElementsAre("mouseleave at inner for inner"));
}

/// Another element around the content is entered, but the pointer stays in the elements inside it.
TEST_P(DonnerControllerUseEventsTest, MoveAfterAnAncestorMovedKeepsWhatIsStillThere) {
  document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <g id="pair">
          <g id="inner">
            <rect id="left" width="10" height="10"/>
            <rect id="right" x="10" width="10" height="10"/>
          </g>
          <g id="wrapper"/>
        </g>
      </defs>
      <use id="first" href="#pair"/>
    </svg>)svg");
  document.setThreadingMode(GetParam());
  controller = DonnerController(document);
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  for (const std::string_view id : {"right", "inner", "wrapper", "pair", "first"}) {
    recordAt(id, {"mouseenter", "mouseleave"});
  }
  EXPECT_THAT(element("wrapper").appendChild(element("inner")).has_value(), Eq(true));
  element("left").remove();

  controller.dispatchPointerEvent(Action::Move, kFirstRight);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseenter at wrapper for wrapper", "mouseenter at right for right"));

  controller.dispatchPointerEvent(Action::Leave, kFirstRight);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseleave at right for right", "mouseleave at inner for inner",
                          "mouseleave at wrapper for wrapper", "mouseleave at pair for pair",
                          "mouseleave at first for first"));
}

TEST_P(DonnerControllerUseEventsTest, MoveBetweenInstancesLeavesTheFirst) {
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  for (const std::string_view id : {"left", "pair", "first", "second", "root"}) {
    recordAt(id, {"mouseenter", "mouseleave"});
  }

  controller.dispatchPointerEvent(Action::Move, kSecondLeft);

  EXPECT_THAT(takeLog(),
              ElementsAre("mouseleave at left for left", "mouseleave at pair for pair",
                          "mouseleave at first for first", "mouseenter at second for second",
                          "mouseenter at pair for pair", "mouseenter at left for left"));
}

TEST_P(DonnerControllerUseEventsTest, ClickOnTwoShapesGoesToTheirCommonAncestor) {
  for (const std::string_view id : {"left", "right", "inner", "pair", "first"}) {
    recordAt(id, {"click"});
  }
  controller.dispatchPointerEvent(Action::Down, kFirstRight);
  const auto result = controller.dispatchPointerEvent(Action::Up, kFirstLeft);

  EXPECT_THAT(takeLog(), ElementsAre("click at pair for pair", "click at first for first"));
  EXPECT_THAT(result.clicked, Optional(element("first")));
  EXPECT_THAT(result.clickedLink, Eq(std::nullopt));
}

TEST_P(DonnerControllerUseEventsTest, PressedShapeThatWasRemovedIsNotClicked) {
  for (const std::string_view id : {"right", "pair", "first", "root"}) {
    recordAt(id, {"click"});
  }
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  element("left").remove();
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kFirstRight).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerUseEventsTest, PressedShapeThatMovedInsideTheInstanceIsClicked) {
  for (const std::string_view id : {"left", "inner", "pair", "first"}) {
    recordAt(id, {"click"});
  }
  element("left").addEventListener("mousedown", [this](DomEvent&) {
    EXPECT_THAT(element("inner").appendChild(element("left")).has_value(), Eq(true));
  });
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  const auto result = controller.dispatchPointerEvent(Action::Up, kFirstLeft);

  EXPECT_THAT(takeLog(), ElementsAre("click at left for left", "click at inner for left",
                                     "click at pair for left", "click at first for first"));
  ASSERT_TRUE(result.clickedLink.has_value());
  EXPECT_THAT(result.clickedLink->linkElement, Eq(element("inner")));
}

TEST_P(DonnerControllerUseEventsTest, PressedShapeThatMovedOutOfTheInstanceIsNotClicked) {
  recordAt("root", {"click"});
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(element("root").appendChild(element("left")).has_value(), Eq(true));
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kFirstRight).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerUseEventsTest, PressedInstanceThatWasReplacedIsNotClicked) {
  recordAt("root", {"click"});
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  element("first").setAttribute("href", "#other");
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kFirstLeft).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

/// The change puts the authored reference back until the document is rendered again.
TEST_P(DonnerControllerUseEventsTest, ListenerCanChangeAUseElementWithAnAnimatedReference) {
  document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <rect id="left" width="10" height="10"/>
        <rect id="other" width="10" height="10"/>
      </defs>
      <use id="first" href="#left">
        <set attributeName="href" to="#other" dur="indefinite"/>
      </use>
    </svg>)svg");
  document.setThreadingMode(GetParam());
  document.setTime(1);
  controller = DonnerController(document);
  for (const std::string_view id : {"left", "other", "first"}) {
    recordAt(id, {"mouseup", "click"});
  }
  element("first").addEventListener(
      "pointerup", [this](DomEvent&) { element("first").setAttribute("class", "pressed"); });
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kFirstLeft).clicked,
              Optional(element("first")));
  EXPECT_THAT(takeLog(), ElementsAre("mouseup at other for other", "mouseup at first for first",
                                     "click at other for other", "click at first for first"));
}

TEST_P(DonnerControllerUseEventsTest, ReleasedShapeThatWasRemovedIsNotClicked) {
  recordAt("root", {"click"});
  element("right").addEventListener("mouseup", [this](DomEvent&) { element("right").remove(); });
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kFirstRight).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

/// The mouse event goes to the `<use>` element, because its earlier content is gone.
TEST_P(DonnerControllerUseEventsTest, ListenerCanReplaceTheInstanceDuringAPress) {
  for (const std::string_view id : {"left", "pair", "other", "first"}) {
    recordAt(id, {"mousedown"});
  }
  element("left").addEventListener(
      "pointerdown", [this](DomEvent&) { element("first").setAttribute("href", "#other"); });
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  EXPECT_THAT(takeLog(), ElementsAre("mousedown at first for first"));
}

TEST_P(DonnerControllerUseEventsTest, MoveAfterTheInstanceWasReplacedOnlyEntersTheNewContent) {
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  for (const std::string_view id : {"left", "pair", "other", "first"}) {
    recordAt(id, {"mouseout", "mouseleave", "mouseover", "mouseenter"});
  }
  element("first").setAttribute("href", "#other");
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseover at other for other", "mouseenter at other for other"));
}

TEST_P(DonnerControllerUseEventsTest, ClickReportsALinkInTheInstance) {
  controller.dispatchPointerEvent(Action::Down, kFirstRight);
  const auto result = controller.dispatchPointerEvent(Action::Up, kFirstRight);
  EXPECT_THAT(result.clicked, Optional(element("first")));
  ASSERT_TRUE(result.clickedLink.has_value());
  EXPECT_THAT(result.clickedLink->linkElement, Eq(element("inner")));
}

TEST_P(DonnerControllerUseEventsTest, ClickInAnInstanceStartsAnAnimation) {
  document.querySelector("animate")->setAttribute("begin", "pair.click");
  controller.dispatchPointerEvent(Action::Down, kFirstLeft);
  controller.dispatchPointerEvent(Action::Up, kFirstLeft);
  EXPECT_THAT(document.animationEvents(-1, 10).events, testing::SizeIs(2));
}

TEST_P(DonnerControllerUseEventsTest, MoveInsideAnInstanceStartsAnAnimation) {
  controller.dispatchPointerEvent(Action::Move, kFirstLeft);
  EXPECT_THAT(document.animationEvents(-1, 10).events, IsEmpty());
  controller.dispatchPointerEvent(Action::Move, kFirstRight);
  EXPECT_THAT(document.animationEvents(-1, 10).events, testing::SizeIs(2));
}

const auto kThreadingModes =
#if DONNER_THREADING_ENABLED
    testing::Values(ThreadingMode::SingleThreaded, ThreadingMode::ConcurrentDom);
#else
    testing::Values(ThreadingMode::SingleThreaded);
#endif

/// An instance of a group with a shape and an instance of another group, which has two shapes.
class DonnerControllerNestedUseEventsTest : public DonnerControllerUseEventsTest {
protected:
  static constexpr std::string_view kNestedDocument = R"(
    <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 100 100">
      <defs>
        <g id="pair">
          <rect id="left" width="10" height="10"/>
          <rect id="right" x="10" width="10" height="10"/>
        </g>
        <g id="middle">
          <use id="inner" href="#pair"/>
          <rect id="side" x="20" width="10" height="10"/>
        </g>
      </defs>
      <use id="outer" href="#middle"/>
    </svg>)";
  static inline const Vector2d kLeft{5, 5};
  static inline const Vector2d kRight{15, 5};
  static inline const Vector2d kSide{25, 5};

  void SetUp() override {
    document = ParseDocument(kNestedDocument);
    document.setThreadingMode(GetParam());
    controller = DonnerController(document);
  }

  /// Write a line for each event at any element, with both ends of the move that it sees.
  void recordMoves(EventListenerOptions options = {},
                   const std::vector<std::string_view>& ids = {"left", "right", "pair", "inner",
                                                               "side", "middle", "outer", "root"}) {
    for (const std::string_view id : ids) {
      for (const std::string_view type : {"mouseout", "mouseleave", "mouseover", "mouseenter"}) {
        element(id).addEventListener(
            type,
            [this](DomEvent& event) {
              log.push_back(std::string(event.type()) + " at " + NameOf(event.currentTarget()) +
                            ": " + NameOf(event.target()) + ", " + NameOf(event.relatedTarget()));
            },
            options);
      }
    }
  }
};

TEST_P(DonnerControllerNestedUseEventsTest, EachUseElementIsTheTargetAroundItsContent) {
  for (const std::string_view id : {"left", "pair", "inner", "middle", "outer", "root"}) {
    recordAt(id, {"mousedown"});
  }
  controller.dispatchPointerEvent(Action::Down, kLeft);
  EXPECT_THAT(takeLog(),
              ElementsAre("mousedown at left for left", "mousedown at pair for left",
                          "mousedown at inner for inner", "mousedown at middle for inner",
                          "mousedown at outer for outer", "mousedown at root for outer"));
}

TEST_P(DonnerControllerNestedUseEventsTest, PressedInstanceThatWasRemovedIsNotClicked) {
  for (const std::string_view id : {"side", "middle", "outer", "root"}) {
    recordAt(id, {"click"});
  }
  controller.dispatchPointerEvent(Action::Down, kLeft);
  element("inner").remove();
  EXPECT_THAT(controller.dispatchPointerEvent(Action::Up, kSide).clicked, Eq(std::nullopt));
  EXPECT_THAT(takeLog(), IsEmpty());
}

TEST_P(DonnerControllerNestedUseEventsTest, MoveInsideTheInnerInstanceStaysThere) {
  controller.dispatchPointerEvent(Action::Move, kLeft);
  recordMoves();
  controller.dispatchPointerEvent(Action::Move, kRight);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at left: left, right", "mouseout at pair: left, right",
                          "mouseleave at left: left, right", "mouseover at right: right, left",
                          "mouseover at pair: right, left", "mouseenter at right: right, left"));
}

TEST_P(DonnerControllerNestedUseEventsTest, MoveOutOfTheInnerInstanceStaysInTheOuterOne) {
  controller.dispatchPointerEvent(Action::Move, kRight);
  recordMoves();
  controller.dispatchPointerEvent(Action::Move, kSide);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at right: right, side", "mouseout at pair: right, side",
                          "mouseout at inner: inner, side", "mouseout at middle: inner, side",
                          "mouseleave at right: right, side", "mouseleave at pair: pair, side",
                          "mouseleave at inner: inner, side", "mouseover at side: side, inner",
                          "mouseover at middle: side, inner", "mouseenter at side: side, inner"));

  controller.dispatchPointerEvent(Action::Move, kLeft);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at side: side, inner", "mouseout at middle: side, inner",
                          "mouseleave at side: side, inner", "mouseover at left: left, side",
                          "mouseover at pair: left, side", "mouseover at inner: inner, side",
                          "mouseover at middle: inner, side", "mouseenter at inner: inner, side",
                          "mouseenter at pair: pair, side", "mouseenter at left: left, side"));
}

/// Also a capturing listener outside the content does not see that an element in it was left.
TEST_P(DonnerControllerNestedUseEventsTest, EventsForLeavingStayInTheirTree) {
  controller.dispatchPointerEvent(Action::Move, kRight);
  recordMoves({.capture = true});
  controller.dispatchPointerEvent(Action::Leave, kRight);

  std::vector<std::string> left = takeLog();
  std::erase_if(left, [](const std::string& line) { return !line.starts_with("mouseleave"); });
  EXPECT_THAT(left,
              ElementsAre("mouseleave at pair: right, none", "mouseleave at right: right, none",
                          "mouseleave at pair: pair, none", "mouseleave at middle: inner, none",
                          "mouseleave at inner: inner, none", "mouseleave at middle: middle, none",
                          "mouseleave at root: outer, none", "mouseleave at outer: outer, none",
                          "mouseleave at root: root, none"));
}

/// The content of the removed instance is still in the document, but the pointer is not over it.
TEST_P(DonnerControllerNestedUseEventsTest, RemovedInnerInstanceReceivesNoEvents) {
  controller.dispatchPointerEvent(Action::Move, kLeft);
  recordMoves();
  element("inner").remove();
  controller.dispatchPointerEvent(Action::Move, kSide);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at middle: middle, side", "mouseover at side: side, middle",
                          "mouseover at middle: side, middle", "mouseenter at side: side, middle"));
}

TEST_P(DonnerControllerNestedUseEventsTest, MoveFromARemovedShapeStaysInTheInstance) {
  controller.dispatchPointerEvent(Action::Move, kLeft);
  recordMoves();
  element("left").remove();
  controller.dispatchPointerEvent(Action::Move, kRight);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at pair: pair, right", "mouseover at right: right, pair",
                          "mouseover at pair: right, pair", "mouseenter at right: right, pair"));
}

TEST_P(DonnerControllerNestedUseEventsTest, ListenerCanRemoveTheInnerInstanceDuringAPress) {
  for (const std::string_view id : {"left", "pair", "middle", "outer"}) {
    recordAt(id, {"mousedown"});
  }
  SVGElement inner = element("inner");
  element("left").addEventListener("pointerdown", [&inner](DomEvent&) { inner.remove(); });
  controller.dispatchPointerEvent(Action::Down, kLeft);
  EXPECT_THAT(takeLog(),
              ElementsAre("mousedown at middle for middle", "mousedown at outer for outer"));
}

TEST_P(DonnerControllerNestedUseEventsTest, ListenerCanRemoveTheInnerInstanceWhileLeavingIt) {
  controller.dispatchPointerEvent(Action::Move, kLeft);
  recordMoves();
  SVGElement inner = element("inner");
  element("left").addEventListener("mouseleave", [&inner](DomEvent&) { inner.remove(); });
  controller.dispatchPointerEvent(Action::Move, kSide);

  std::vector<std::string> left = takeLog();
  std::erase_if(left, [](const std::string& line) { return !line.starts_with("mouseleave"); });
  EXPECT_THAT(left, ElementsAre("mouseleave at left: left, side"));
}

/// The two ends of the move are different instances, although the element is the same.
TEST_P(DonnerControllerNestedUseEventsTest, MoveBetweenAnElementAndItsInstance) {
  document = ParseDocument(R"(
    <svg xmlns="http://www.w3.org/2000/svg" id="root" viewBox="0 0 100 100">
      <defs>
        <g id="dots">
          <rect id="dot" width="10" height="10"/>
          <use id="copy" href="#dot" x="10"/>
        </g>
      </defs>
      <use id="outer" href="#dots"/>
    </svg>)");
  document.setThreadingMode(GetParam());
  controller = DonnerController(document);
  controller.dispatchPointerEvent(Action::Move, kLeft);
  recordMoves({}, {"dot", "copy", "dots", "outer", "root"});
  controller.dispatchPointerEvent(Action::Move, kRight);
  EXPECT_THAT(takeLog(),
              ElementsAre("mouseout at dot: dot, copy", "mouseout at dots: dot, copy",
                          "mouseleave at dot: dot, copy", "mouseover at dot: dot, dot",
                          "mouseover at copy: copy, dot", "mouseover at dots: copy, dot",
                          "mouseenter at copy: copy, dot", "mouseenter at dot: dot, dot"));
}

#if DONNER_THREADING_ENABLED
/// Two threads move the focus, and one of them also removes and inserts an element that has it.
TEST(DonnerControllerConcurrencyTest, ThreadsMoveTheFocusAtTheSameTime) {
  SVGDocument document = ParseDocument(kDocument);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  const auto focused = std::make_shared<std::atomic<int>>(0);
  const auto blurred = std::make_shared<std::atomic<int>>(0);
  document.addEventListener("focus", [focused](DomEvent&) { ++*focused; }, {.capture = true});
  document.addEventListener("blur", [blurred](DomEvent&) { ++*blurred; }, {.capture = true});

  constexpr int kRounds = 100;
  const auto work = [&](std::string_view id) {
    for (int i = 0; i < kRounds; ++i) {
      SVGElement element = document.getElementById(id).value();
      element.focus();
      std::ignore = document.activeElement();
      element.blur();
    }
  };
  std::thread first(work, "link");
  std::thread second(work, "c");
  first.join();
  second.join();

  // Each element that got the focus lost it once.
  EXPECT_THAT(focused->load(), testing::Gt(0));
  EXPECT_THAT(blurred->load(), Eq(focused->load()));
  EXPECT_THAT(document.activeElement(), Eq(document.svgElement()));

  std::thread mover([&] {
    for (int i = 0; i < kRounds; ++i) {
      SVGElement g = document.getElementById("g").value();
      g.remove();
      EXPECT_THAT(document.svgElement().appendChild(g).has_value(), Eq(true));
    }
  });
  const SVGElement c = document.getElementById("c").value();
  for (int i = 0; i < kRounds; ++i) {
    if (const std::optional<SVGElement> inGroup = document.getElementById("link")) {
      inGroup->focus();
    }
    c.focus();
  }
  mover.join();
  EXPECT_THAT(document.activeElement(), Eq(c));
}
#endif

INSTANTIATE_TEST_SUITE_P(ThreadingModes, DonnerControllerEventsTest, kThreadingModes);
INSTANTIATE_TEST_SUITE_P(ThreadingModes, DonnerControllerTextEventsTest, kThreadingModes);
INSTANTIATE_TEST_SUITE_P(ThreadingModes, DonnerControllerAnimationPathTest, kThreadingModes);
INSTANTIATE_TEST_SUITE_P(ThreadingModes, DonnerControllerUseEventsTest, kThreadingModes);
INSTANTIATE_TEST_SUITE_P(ThreadingModes, DonnerControllerNestedUseEventsTest, kThreadingModes);

}  // namespace
}  // namespace donner::svg
