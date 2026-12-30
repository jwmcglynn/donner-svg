/// @file
/// Tests for event listeners and dispatch: \ref donner::svg::DomEvent.

#include "donner/svg/DomEvent.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGWriter.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;

constexpr std::string_view kDocument =
    R"(<svg xmlns="http://www.w3.org/2000/svg" id="root"><g id="g"><rect id="r" width="10" height="10"/></g><circle id="c" r="5"/></svg>)";

SVGDocument ParseDocument(std::string_view source) {
  ParseWarningSink warnings;
  ParseResult<SVGDocument> result = parser::SVGParser::ParseSVG(source, warnings);
  EXPECT_THAT(result, NoParseError());
  return std::move(result).result();
}

/// Runs with and without locking of the document.
class DomEventTest : public testing::TestWithParam<ThreadingMode> {
protected:
  void SetUp() override { document.setThreadingMode(GetParam()); }

  SVGElement element(std::string_view id) { return document.getElementById(id).value(); }

  /// Write a line to \ref log for each call.
  EventCallback record(std::string_view name) {
    return [this, name = std::string(name)](DomEvent& event) {
      const std::string current =
          event.currentTarget() ? std::string(event.currentTarget()->id()) : "document";
      log.push_back(name + " " + testing::PrintToString(event.eventPhase()) + " " + current);
    };
  }

  /// Listen on every element from the document to `r`, for both ways.
  void recordAll(std::string_view type) {
    document.addEventListener(type, record("capture"), {.capture = true});
    document.addEventListener(type, record("bubble"));
    for (const std::string_view id : {"root", "g", "r"}) {
      element(id).addEventListener(type, record("capture"), {.capture = true});
      element(id).addEventListener(type, record("bubble"));
    }
  }

  SVGDocument document = ParseDocument(kDocument);
  std::vector<std::string> log;
};

TEST_P(DomEventTest, BubblingEventGoesDownAndUp) {
  recordAll("click");
  DomEvent event("click", {.bubbles = true});

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log,
              ElementsAre("capture Capturing document", "capture Capturing root",
                          "capture Capturing g", "capture AtTarget r", "bubble AtTarget r",
                          "bubble Bubbling g", "bubble Bubbling root", "bubble Bubbling document"));
  EXPECT_THAT(event.target(), testing::Optional(element("r")));
  EXPECT_THAT(event.currentTarget(), Eq(std::nullopt));
  EXPECT_THAT(event.eventPhase(), Eq(DomEvent::Phase::None));
}

TEST_P(DomEventTest, EventThatDoesNotBubbleEndsAtTheTarget) {
  recordAll("focus");
  DomEvent event("focus");

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("capture Capturing document", "capture Capturing root",
                               "capture Capturing g", "capture AtTarget r", "bubble AtTarget r"));
}

TEST_P(DomEventTest, DocumentIsATarget) {
  recordAll("load");
  DomEvent event("load", {.bubbles = true});

  EXPECT_THAT(document.dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("capture AtTarget document", "bubble AtTarget document"));
  EXPECT_THAT(event.target(), Eq(std::nullopt));
}

TEST_P(DomEventTest, ElementOutsideTheDocumentDoesNotReachIt) {
  recordAll("click");
  const SVGElement rect = element("r");
  element("g").remove();
  log.clear();
  DomEvent event("click", {.bubbles = true});

  EXPECT_THAT(rect.dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("capture Capturing g", "capture AtTarget r", "bubble AtTarget r",
                               "bubble Bubbling g"));
}

TEST_P(DomEventTest, OnlyListenersWithTheSameNameAreCalled) {
  element("r").addEventListener("click", record("click"));
  element("r").addEventListener("Click", record("Click"));
  element("r").addEventListener("my-event", record("my-event"));
  DomEvent event("my-event");

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("my-event AtTarget r"));
}

TEST_P(DomEventTest, ListenersRunInTheOrderInWhichTheyWereAdded) {
  for (const std::string_view name : {"1", "2", "3"}) {
    element("r").addEventListener("click", record(name));
  }
  DomEvent event("click");

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("1 AtTarget r", "2 AtTarget r", "3 AtTarget r"));
}

TEST_P(DomEventTest, StopPropagationFinishesTheCurrentElement) {
  element("g").addEventListener("click", [](DomEvent& event) { event.stopPropagation(); },
                                {.capture = true});
  element("g").addEventListener("click", record("second"), {.capture = true});
  element("r").addEventListener("click", record("target"));
  DomEvent event("click", {.bubbles = true});

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("second Capturing g"));
}

TEST_P(DomEventTest, StopImmediatePropagationSkipsAllOtherListeners) {
  element("r").addEventListener("click", [](DomEvent& event) { event.stopImmediatePropagation(); });
  element("r").addEventListener("click", record("second"));
  element("g").addEventListener("click", record("parent"));
  DomEvent event("click", {.bubbles = true});

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, IsEmpty());
}

TEST_P(DomEventTest, EventCanBeSentAgainAfterItWasStopped) {
  const ListenerHandle stop = element("r").addEventListener(
      "click", [](DomEvent& event) { event.stopImmediatePropagation(); });
  element("r").addEventListener("click", record("second"));
  DomEvent event("click");
  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));
  EXPECT_TRUE(element("r").removeEventListener(stop));

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("second AtTarget r"));
}

TEST_P(DomEventTest, PreventDefaultNeedsACancelableEventAndAnActiveListener) {
  const EventCallback prevent = [](DomEvent& event) { event.preventDefault(); };
  element("r").addEventListener("click", prevent);
  element("r").addEventListener("scroll", prevent, {.passive = true});

  DomEvent cancelable("click", {.cancelable = true});
  EXPECT_THAT(element("r").dispatchEvent(cancelable), HoldsValue(false));
  EXPECT_TRUE(cancelable.defaultPrevented());

  DomEvent notCancelable("click");
  EXPECT_THAT(element("r").dispatchEvent(notCancelable), HoldsValue(true));

  DomEvent passive("scroll", {.cancelable = true});
  EXPECT_THAT(element("r").dispatchEvent(passive), HoldsValue(true));
}

TEST_P(DomEventTest, StatusFollowsTheEventToItsEnd) {
  std::shared_ptr<const DomEvent::Status> status;
  element("r").addEventListener("click", [&status](DomEvent& event) {
    EXPECT_TRUE(status->isDispatching);
    event.preventDefault();
  });
  {
    DomEvent event("click", {.cancelable = true});
    status = event.status();
    EXPECT_FALSE(status->isDispatching);
    EXPECT_FALSE(status->defaultPrevented);
    EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(false));
    EXPECT_FALSE(status->isDispatching);
    EXPECT_FALSE(status->hasEnded);
  }
  EXPECT_TRUE(status->defaultPrevented);
  EXPECT_TRUE(status->hasEnded);
}

TEST_P(DomEventTest, OnceListenerRunsOnceEvenIfItSendsTheEventAgain) {
  element("r").addEventListener("click",
                                [this](DomEvent&) {
                                  log.push_back("once");
                                  DomEvent nested("click");
                                  EXPECT_THAT(element("r").dispatchEvent(nested), HoldsValue(true));
                                },
                                {.once = true});
  DomEvent event("click");

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));
  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("once"));
}

TEST_P(DomEventTest, RemovedListenerIsNotCalled) {
  ListenerHandle second;
  element("r").addEventListener("click", [&](DomEvent&) {
    log.push_back("first");
    EXPECT_TRUE(element("r").removeEventListener(second));
  });
  second = element("r").addEventListener("click", record("second"));
  DomEvent event("click");

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("first"));
}

TEST_P(DomEventTest, RemoveEventListenerFindsOnlyItsOwn) {
  const ListenerHandle listener = element("r").addEventListener("click", record("r"));
  EXPECT_FALSE(element("g").removeEventListener(listener));
  EXPECT_FALSE(document.removeEventListener(listener));
  EXPECT_FALSE(element("r").removeEventListener(ListenerHandle()));
  EXPECT_TRUE(element("r").removeEventListener(listener));
  EXPECT_FALSE(element("r").removeEventListener(listener));

  const ListenerHandle ofDocument = document.addEventListener("click", record("document"));
  EXPECT_TRUE(document.removeEventListener(ofDocument));
}

TEST_P(DomEventTest, EmptyCallbackIsNotAdded) {
  EXPECT_FALSE(element("r").addEventListener("click", EventCallback()));
}

/// The DOM copies the list of listeners once for each phase, also at the target.
TEST_P(DomEventTest, AddedListenerRunsOnlyInALaterPhase) {
  element("r").addEventListener(
      "click",
      [this](DomEvent&) {
        element("r").addEventListener("click", record("late capture"), {.capture = true});
        element("r").addEventListener("click", record("late"), {.once = true});
      },
      {.capture = true, .once = true});
  DomEvent event("click");

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("late AtTarget r"));
}

TEST_P(DomEventTest, TreeChangesDoNotChangeThePath) {
  recordAll("click");
  element("root").addEventListener("click",
                                   [this](DomEvent&) {
                                     const SVGElement rect = element("r");
                                     element("g").removeChild(rect);
                                     element("c").appendChild(rect);
                                   },
                                   {.capture = true, .once = true});
  DomEvent event("click", {.bubbles = true});

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log,
              ElementsAre("capture Capturing document", "capture Capturing root",
                          "capture Capturing g", "capture AtTarget r", "bubble AtTarget r",
                          "bubble Bubbling g", "bubble Bubbling root", "bubble Bubbling document"));
}

TEST_P(DomEventTest, ListenerCanRemoveItsElement) {
  element("r").addEventListener("click", [](DomEvent& event) {
    SVGElement self = *event.currentTarget();
    self.remove();
  });
  element("g").addEventListener("click", record("parent"));
  DomEvent event("click", {.bubbles = true});

  EXPECT_THAT(element("r").dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, ElementsAre("parent Bubbling g"));
  EXPECT_THAT(document.getElementById("r"), Eq(std::nullopt));
}

TEST_P(DomEventTest, ListenersAreReleasedWithTheirElement) {
  const auto token = std::make_shared<int>(0);
  element("r").addEventListener("click", [token](DomEvent&) {});
  ASSERT_THAT(token.use_count(), Eq(2));

  element("g").remove();

  EXPECT_THAT(token.use_count(), Eq(1));
}

/// A callback can hold the last handle of another element, which is then freed while the collector
/// runs.
TEST_P(DomEventTest, CallbackOfAFreedElementReleasesAnotherElement) {
  const auto token = std::make_shared<int>(0);
  {
    SVGElement other = SVGElement::CreateElement(document, "g").value();
    other.addEventListener("click", [token](DomEvent&) {});
    element("r").addEventListener("click", [other](DomEvent&) {});
  }
  ASSERT_THAT(token.use_count(), Eq(2));

  element("g").remove();
  // The next change of the tree frees what the collector had to put off.
  element("c").remove();

  EXPECT_THAT(token.use_count(), Eq(1));
}

TEST_P(DomEventTest, CopiedElementHasNoListeners) {
  element("r").addEventListener("click", record("original"));
  const SVGElement copy = element("r").cloneNode(true);
  DomEvent event("click");

  EXPECT_THAT(copy.dispatchEvent(event), HoldsValue(true));

  EXPECT_THAT(log, IsEmpty());
}

TEST_P(DomEventTest, ListenersDoNotChangeTheDocument) {
  const std::string before = WriteSvg(document).value();
  const auto revision = document.handle()->mutationSequence();

  element("r").addEventListener("click", record("r"));

  EXPECT_THAT(WriteSvg(document).value(), Eq(before));
  EXPECT_THAT(document.handle()->mutationSequence(), Eq(revision));
}

INSTANTIATE_TEST_SUITE_P(ThreadingModes, DomEventTest,
#if DONNER_THREADING_ENABLED
                         testing::Values(ThreadingMode::SingleThreaded,
                                         ThreadingMode::ConcurrentDom)
#else
                         testing::Values(ThreadingMode::SingleThreaded)
#endif
);

#if DONNER_THREADING_ENABLED
TEST(DomEventConcurrencyTest, ThreadsSendAddAndRemoveAtTheSameTime) {
  SVGDocument document = ParseDocument(kDocument);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  const auto calls = std::make_shared<std::atomic<int>>(0);
  document.getElementById("r")->addEventListener("click", [calls](DomEvent& event) {
    ++*calls;
    event.currentTarget()->setAttribute("fill", "red");
  });

  constexpr int kRounds = 200;
  const auto work = [&] {
    for (int i = 0; i < kRounds; ++i) {
      SVGElement rect = document.getElementById("r").value();
      const ListenerHandle listener = rect.addEventListener("click", [](DomEvent&) {});
      DomEvent event("click", {.bubbles = true});
      EXPECT_THAT(rect.dispatchEvent(event), HoldsValue(true));
      EXPECT_TRUE(rect.removeEventListener(listener));
    }
  };
  std::thread first(work);
  std::thread second(work);
  first.join();
  second.join();

  EXPECT_THAT(calls->load(), Eq(2 * kRounds));
}

TEST(DomEventDeathTest, SendingWhileHoldingAccessStops) {
  SVGDocument document = ParseDocument(kDocument);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  const SVGElement rect = document.getElementById("r").value();

  EXPECT_DEATH(
      {
        const DocumentWriteAccess access = document.writeAccess();
        DomEvent event("click");
        std::ignore = rect.dispatchEvent(event);
      },
      "An event cannot be sent while this thread holds document access");
}
#endif

}  // namespace
}  // namespace donner::svg
