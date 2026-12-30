/// @file
/// A view that is created or destroyed while another thread uses its document.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <latch>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using donner::components::TreeMutationContext;
using testing::Eq;
using testing::IsEmpty;
using testing::Optional;

/// Only a thread that waits for the wrong thing needs this long.
constexpr std::chrono::seconds kStuck{60};

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

TreeMutationContext& MutationsOf(SVGDocument& document) {
  return document.unsafeRegistry().ctx().get<TreeMutationContext>();
}

/// A thread that draws has write access. The view can be destroyed meanwhile, without waiting and
/// without a change of the registry.
TEST(SourceViewThreads, DestructionLeavesADocumentInUseAlone) {
  std::optional<SourceView> view = OpenView(InSvg("<rect id=\"r\"/>"));
  SVGDocument document = view->document();
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  std::promise<void> draws;
  std::promise<void> destroyed;

  std::thread worker([&] {
    const DocumentWriteAccess access = document.writeAccess();
    const auto before = MutationsOf(document).observer;
    draws.set_value();
    EXPECT_THAT(destroyed.get_future().wait_for(kStuck), Eq(std::future_status::ready));
    const auto& after = MutationsOf(document).observer;
    EXPECT_FALSE(before.owner_before(after) || after.owner_before(before));
    EXPECT_FALSE(MutationsOf(document).hasObserver());
  });
  draws.get_future().wait();
  view.reset();
  destroyed.set_value();
  worker.join();

  EXPECT_THAT(Find(document, "#r").setAttribute("width", "5"), Succeeds());
  EXPECT_THAT(Find(document, "#r").getAttribute("width"), Optional(Eq("5")));
  EXPECT_THAT(SourceView::Attach(document), Succeeds());
}

/// The view is destroyed after its check of a change and before the commit.
TEST(SourceViewThreads, DestructionDuringAChange) {
  std::optional<SourceView> view = OpenView(InSvg("<rect id=\"r\"/>"));
  SVGDocument document = view->document();
  std::promise<void> changes;
  std::promise<void> destroyed;
  MutationsOf(document).modelHooks.applyAttribute =
      [&, next = MutationsOf(document).modelHooks.applyAttribute](
          EntityHandle element, const xml::XMLQualifiedNameRef& name, bool removed,
          bool markSettledTransformPaint) {
        changes.set_value();
        EXPECT_THAT(destroyed.get_future().wait_for(kStuck), Eq(std::future_status::ready));
        next(element, name, removed, markSettledTransformPaint);
      };
  const SVGElement rect = Find(document, "#r");
  document.setThreadingMode(ThreadingMode::ConcurrentDom);

  std::thread worker([&] {
    SVGElement changed = rect;
    EXPECT_THAT(changed.setAttribute("data-a", "1"), Succeeds());
  });
  changes.get_future().wait();
  view.reset();
  destroyed.set_value();
  worker.join();

  EXPECT_THAT(rect.getAttribute("data-a"), Optional(Eq("1")));
  Expected<SourceView, DomError> again = SourceView::Attach(document);
  ASSERT_THAT(again, Succeeds());
  document.setThreadingMode(ThreadingMode::SingleThreaded);
  EXPECT_THAT(DifferencesInContent(*again), IsEmpty());
}

/// A document has one view, also if two threads want to create it at the same time.
TEST(SourceViewThreads, OnlyOneOfTwoThreadsAttaches) {
  constexpr int kRounds = 100;
  for (int round = 0; round < kRounds; ++round) {
    SCOPED_TRACE(round);
    std::optional<SourceView> opened = OpenView(InSvg("<rect/>"));
    SVGDocument document = opened->document();
    opened.reset();
    document.setThreadingMode(ThreadingMode::ConcurrentDom);
    std::latch start{2};
    std::array<std::optional<SourceView>, 2> views;
    const auto attach = [&](std::optional<SourceView>& view) {
      start.arrive_and_wait();
      if (Expected<SourceView, DomError> attached = SourceView::Attach(document)) {
        view = std::move(*attached);
      }
    };
    std::thread other([&] { attach(views[1]); });
    attach(views[0]);
    other.join();
    EXPECT_THAT(views[0].has_value() + views[1].has_value(), Eq(1));
  }
}

/// Run \p change inside a read access of this thread, while another thread also reads.
void RunBesideAnotherReader(SVGDocument document, const std::function<void()>& change) {
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  std::promise<void> reads;
  std::promise<void> done;
  std::thread reader([&] {
    const DocumentReadAccess access = document.readAccess();
    reads.set_value();
    done.get_future().wait();
  });
  reads.get_future().wait();
  {
    const DocumentReadAccess access = document.readAccess();
    change();
  }
  done.set_value();
  reader.join();
  document.setThreadingMode(ThreadingMode::SingleThreaded);
}

/// Exit with 0 if a replacement beside another reader is refused and possible later.
[[noreturn]] void ExitAfterReplacementBesideAnotherReader() {
  SourceView view = OpenView(InSvg("<g><rect/></g>"));
  const ViewState before = StateOf(view);
  const std::vector<SourceView::ElementReplacement> replacements{
      {.parent = Find(view.document(), "g"),
       .original = Find(view.document(), "rect"),
       .replacement = SVGElement::CreateElement(view.document(), "circle").value()}};
  Expected<void, DomError> result;
  RunBesideAnotherReader(view.document(), [&] { result = view.replaceElements(replacements); });

  EXPECT_THAT(result, testing::Not(Succeeds()));
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(view.replaceElements(replacements), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g><circle/></g>")));
  std::_Exit(testing::Test::HasFailure() ? 1 : 0);
}

/// Exit with 0 if a view beside another reader is refused and possible later.
[[noreturn]] void ExitAfterAttachBesideAnotherReader() {
  std::optional<SourceView> opened = OpenView(InSvg("<rect/>"));
  SVGDocument document = opened->document();
  opened.reset();
  RunBesideAnotherReader(
      document, [&] { EXPECT_THAT(SourceView::Attach(document), testing::Not(Succeeds())); });
  EXPECT_THAT(SourceView::Attach(document), Succeeds());
  std::_Exit(testing::Test::HasFailure() ? 1 : 0);
}

/// Neither can get the exclusive access that it needs. This is no reason to stop the program.
TEST(SourceViewBesideAnotherReaderDeathTest, ReplacementIsRefused) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(ExitAfterReplacementBesideAnotherReader(), testing::ExitedWithCode(0), "");
}

TEST(SourceViewBesideAnotherReaderDeathTest, AttachIsRefused) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(ExitAfterAttachBesideAnotherReader(), testing::ExitedWithCode(0), "");
}

/// The result of \ref SourceView::document is a handle of the document. The view keeps its own.
TEST(SourceViewDocument, AssignmentDoesNotChangeTheView) {
  SourceView view = OpenView(InSvg("<rect id=\"r\"/>"));
  SourceView other = OpenView(InSvg("<circle/>"));
  const SVGDocumentHandle handle = view.document().handle();

  view.document() = other.document();

  EXPECT_THAT(view.document().handle(), Eq(handle));
  EXPECT_THAT(Find(view.document(), "#r").setAttribute("width", "5"), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"r\" width=\"5\"/>")));
  EXPECT_THAT(other.sourceText(), Eq(InSvg("<circle/>")));
}

}  // namespace
}  // namespace donner::svg::source
