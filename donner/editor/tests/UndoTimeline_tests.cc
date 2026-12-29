#include "donner/editor/UndoTimeline.h"

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace donner::editor {
namespace {

void ApplyStepToBuffer(std::string& buffer, const UndoStep& step) {
  for (const UndoTextChange& change : step.changes) {
    ASSERT_LE(change.offset + change.oldBytes.size(), buffer.size());
    ASSERT_EQ(buffer.substr(change.offset, change.oldBytes.size()), change.oldBytes);
    buffer.replace(change.offset, change.oldBytes.size(), change.newBytes);
  }
}

UndoStep MakeStep(std::size_t offset, std::string oldBytes, std::string newBytes,
                  UndoOrigin origin = UndoOrigin::Canvas) {
  return UndoStep{
      .origin = origin,
      .changes = {UndoTextChange{
          .offset = offset, .oldBytes = std::move(oldBytes), .newBytes = std::move(newBytes)}},
  };
}

TEST(UndoTimelineTest, EmptyByDefault) {
  UndoTimeline timeline;
  EXPECT_FALSE(timeline.canUndo());
  EXPECT_FALSE(timeline.canRedo());
  EXPECT_EQ(timeline.entryCount(), 0u);
  EXPECT_THAT(timeline.undo(), testing::Eq(std::nullopt));
}

TEST(UndoTimelineTest, MinimalTextChangeRoundTrips) {
  const std::string before = R"(<svg><rect x="10"/></svg>)";
  const std::string after = R"(<svg><rect x="250" fill="red"/></svg>)";
  const std::optional<UndoTextChange> change = computeMinimalUndoTextChange(before, after);
  ASSERT_THAT(change, testing::Ne(std::nullopt));

  std::string buffer = before;
  UndoStep forward{.changes = {*change}};
  ApplyStepToBuffer(buffer, forward);
  EXPECT_EQ(buffer, after);

  ApplyStepToBuffer(buffer, forward.reversed());
  EXPECT_EQ(buffer, before);
}

TEST(UndoTimelineTest, MultiChangeStepReversesInReverseOrder) {
  std::string buffer = "abcdef";
  UndoStep step{
      .changes =
          {
              UndoTextChange{.offset = 1, .oldBytes = "bc", .newBytes = "XYZ"},
              UndoTextChange{.offset = 5, .oldBytes = "e", .newBytes = "1234"},
          },
      .selectionBefore = {10u},
      .selectionAfter = {20u},
      .cursorBefore = 3u,
      .cursorAfter = 9u,
  };
  ApplyStepToBuffer(buffer, step);
  EXPECT_EQ(buffer, "aXYZd1234f");

  const UndoStep inv = step.reversed();
  EXPECT_EQ(inv.selectionBefore, std::vector<std::size_t>{20u});
  EXPECT_EQ(inv.selectionAfter, std::vector<std::size_t>{10u});
  EXPECT_EQ(inv.cursorBefore, std::optional<std::size_t>(9u));
  EXPECT_EQ(inv.cursorAfter, std::optional<std::size_t>(3u));
  ApplyStepToBuffer(buffer, inv);
  EXPECT_EQ(buffer, "abcdef");
}

TEST(UndoTimelineTest, RecordUndoAndRedoRestoreExactBytes) {
  std::string buffer = R"(<svg><rect/></svg>)";
  UndoTimeline timeline;

  UndoStep move = MakeStep(10, "", R"svg( transform="translate(25, 40)")svg");
  ApplyStepToBuffer(buffer, move);
  timeline.record("Move element", move);

  EXPECT_EQ(timeline.entryCount(), 1u);
  EXPECT_TRUE(timeline.canUndo());
  EXPECT_THAT(timeline.nextUndoLabel(), testing::Optional(std::string_view("Move element")));

  const std::optional<UndoStep> undone = timeline.undo();
  ASSERT_THAT(undone, testing::Ne(std::nullopt));
  ApplyStepToBuffer(buffer, *undone);
  EXPECT_EQ(buffer, R"(<svg><rect/></svg>)");
  EXPECT_EQ(timeline.entryCount(), 2u);
  EXPECT_TRUE(timeline.canRedo());

  const std::optional<UndoStep> redone = timeline.redo();
  ASSERT_THAT(redone, testing::Ne(std::nullopt));
  ApplyStepToBuffer(buffer, *redone);
  EXPECT_EQ(buffer, R"svg(<svg><rect transform="translate(25, 40)"/></svg>)svg");
  EXPECT_FALSE(timeline.canRedo());
}

TEST(UndoTimelineTest, UndoOfUndoReappliesOriginalChange) {
  std::string buffer = R"(<svg><rect/></svg>)";
  UndoTimeline timeline;

  UndoStep move = MakeStep(10, "", R"svg( transform="translate(30, 50)")svg");
  ApplyStepToBuffer(buffer, move);
  timeline.record("Move", move);

  {
    const auto restored = timeline.undo();
    ASSERT_THAT(restored, testing::Ne(std::nullopt));
    ApplyStepToBuffer(buffer, *restored);
    EXPECT_EQ(buffer, R"(<svg><rect/></svg>)");
  }

  timeline.breakUndoChain();
  {
    const auto restored = timeline.undo();
    ASSERT_THAT(restored, testing::Ne(std::nullopt));
    ApplyStepToBuffer(buffer, *restored);
    EXPECT_EQ(buffer, R"svg(<svg><rect transform="translate(30, 50)"/></svg>)svg");
  }
}

TEST(UndoTimelineTest, RevisionChangesWithTheHistory) {
  UndoTimeline timeline;
  const UndoStep step = MakeStep(0, "a", "b");
  std::uint64_t revision = timeline.revision();
  const auto changed = [&timeline, &revision] {
    const bool different = timeline.revision() != revision;
    revision = timeline.revision();
    return different;
  };

  EXPECT_THAT(timeline.undo(), testing::Eq(std::nullopt));
  EXPECT_FALSE(changed()) << "nothing to undo";
  timeline.record("Move", step);
  EXPECT_TRUE(changed()) << "record";
  ASSERT_THAT(timeline.undo(), testing::Ne(std::nullopt));
  EXPECT_TRUE(changed()) << "undo";
  ASSERT_THAT(timeline.redo(), testing::Ne(std::nullopt));
  EXPECT_TRUE(changed()) << "redo";
  timeline.beginTransaction("Edit");
  EXPECT_FALSE(changed()) << "an open transaction";
  timeline.appendTransactionChanges(step.changes);
  timeline.commitTransaction();
  EXPECT_TRUE(changed()) << "commit";
  timeline.clear();
  EXPECT_TRUE(changed()) << "clear";
}

TEST(UndoTimelineTest, TransactionsSupportNestingCommitAndAbort) {
  UndoTimeline timeline;
  EXPECT_FALSE(timeline.inTransaction());

  timeline.beginTransaction("Outer");
  timeline.beginTransaction("Inner");
  EXPECT_TRUE(timeline.inTransaction());
  const UndoTextChange c{.offset = 0, .oldBytes = "a", .newBytes = "b"};
  timeline.appendTransactionChanges(std::span(&c, 1));
  timeline.commitTransaction();

  EXPECT_FALSE(timeline.inTransaction());
  EXPECT_EQ(timeline.entryCount(), 1u);
  EXPECT_THAT(timeline.nextUndoLabel(), testing::Optional(std::string_view("Outer")));

  timeline.beginTransaction("Aborted");
  timeline.appendTransactionChanges(std::span(&c, 1));
  timeline.abortTransaction();
  EXPECT_FALSE(timeline.inTransaction());
  EXPECT_EQ(timeline.entryCount(), 1u);
}

TEST(UndoTimelineTest, CommitWithoutATransactionDoesNothing) {
  UndoTimeline timeline;
  timeline.commitTransaction({1u});
  EXPECT_FALSE(timeline.inTransaction());
  EXPECT_EQ(timeline.entryCount(), 0u);
  EXPECT_FALSE(timeline.canUndo());

  timeline.record("Move element", MakeStep(0, "a", "b"));
  EXPECT_THAT(timeline.undo(), testing::Ne(std::nullopt));
  const std::uint64_t revision = timeline.revision();
  const std::size_t entryCount = timeline.entryCount();
  timeline.commitTransaction({1u});

  EXPECT_EQ(timeline.revision(), revision);
  EXPECT_EQ(timeline.entryCount(), entryCount);
  EXPECT_TRUE(timeline.canRedo());
}

TEST(UndoTimelineTest, NextUndoLabelTracksUndoChainCursorAndClearResets) {
  UndoTimeline timeline;
  timeline.record("A", MakeStep(0, "a", "b"));
  timeline.record("B", MakeStep(0, "b", "c"));

  EXPECT_THAT(timeline.nextUndoLabel(), testing::Optional(std::string_view("B")));
  ASSERT_THAT(timeline.undo(), testing::Ne(std::nullopt));
  EXPECT_THAT(timeline.nextUndoLabel(), testing::Optional(std::string_view("A")));
  ASSERT_THAT(timeline.undo(), testing::Ne(std::nullopt));
  EXPECT_THAT(timeline.nextUndoLabel(), testing::Eq(std::nullopt));

  timeline.clear();
  EXPECT_EQ(timeline.entryCount(), 0u);
  EXPECT_FALSE(timeline.canUndo());
}

TEST(UndoTimelineTest, HistoryByteLimitDropsTheOldestSteps) {
  UndoTimeline timeline;
  timeline.setMaxHistoryBytes(3 * std::string_view("Axy").size());
  timeline.record("A", MakeStep(0, "0", "1"));
  timeline.record("B", MakeStep(0, "1", "2"));
  timeline.record("C", MakeStep(0, "2", "3"));
  EXPECT_THAT(timeline.entryCount(), testing::Eq(3u));

  timeline.record("D", MakeStep(0, "3", "4"));
  EXPECT_THAT(timeline.entryCount(), testing::Eq(3u));
  EXPECT_THAT(timeline.nextUndoLabel(), testing::Optional(std::string_view("D")));

  timeline.setMaxHistoryBytes(1);
  EXPECT_THAT(timeline.entryCount(), testing::Eq(1u)) << "The last step can always be undone";
  EXPECT_THAT(timeline.undo(), testing::Optional(MakeStep(0, "4", "3")));
}

/// An undo or redo whose step cannot be applied leaves no trace, also if its entry was too much for
/// the limit and older steps were dropped.
TEST(UndoTimelineTest, AFailedStepLeavesNothingWhenTheLimitDropsOthers) {
  UndoTimeline timeline;
  timeline.setMaxHistoryBytes(12);
  timeline.record("A", MakeStep(0, "0", "1"));
  timeline.record("B", MakeStep(0, "1", "2"));

  ASSERT_THAT(timeline.undo(), testing::Optional(MakeStep(0, "2", "1")));
  ASSERT_THAT(timeline.entryCount(), testing::Lt(3u)) << "The limit must drop a step here";
  timeline.skipFailedHistoryStep();
  EXPECT_FALSE(timeline.canRedo());

  timeline.clear();
  timeline.setMaxHistoryBytes(16);
  timeline.record("A", MakeStep(0, "0", "1"));
  timeline.record("B", MakeStep(0, "1", "2"));
  ASSERT_THAT(timeline.undo(), testing::Optional(MakeStep(0, "2", "1")));
  const std::size_t entries = timeline.entryCount();
  ASSERT_THAT(timeline.redo(), testing::Optional(MakeStep(0, "1", "2")));
  ASSERT_THAT(timeline.entryCount(), testing::Le(entries)) << "The limit must drop a step here";
  const std::size_t entriesWithRedo = timeline.entryCount();
  timeline.skipFailedHistoryStep();
  EXPECT_THAT(timeline.entryCount(), testing::Eq(entriesWithRedo - 1));
  EXPECT_FALSE(timeline.canRedo());
}

/// Dropped steps move the indices of the others. Each step must still fit the text, whatever the
/// mix of edits, undo and redo was.
TEST(UndoTimelineTest, StepsFitTheTextWhenTheLimitDropsOthers) {
  for (std::size_t limit = 0; limit < 400; limit += 7) {
    SCOPED_TRACE(testing::Message() << "limit " << limit);
    std::mt19937 random(static_cast<std::uint32_t>(limit));
    UndoTimeline timeline;
    timeline.setMaxHistoryBytes(limit);
    std::string text = "text";
    for (int i = 0; i < 400; ++i) {
      std::optional<UndoStep> step;
      switch (random() % 8) {
        case 0:
        case 1:
        case 2: step = timeline.undo(); break;
        case 3:
        case 4: step = timeline.redo(); break;
        case 5: timeline.breakUndoChain(); break;
        default: {
          const std::size_t offset = random() % (text.size() + 1);
          step = MakeStep(offset, text.substr(offset, random() % 4),
                          std::string(random() % 5, static_cast<char>('a' + random() % 26)));
          timeline.record("Edit", *step);
        }
      }
      if (step.has_value()) {
        ASSERT_NO_FATAL_FAILURE(ApplyStepToBuffer(text, *step)) << "after " << i << " steps";
      }
      ASSERT_TRUE(timeline.retainedBytes() <= limit || timeline.entryCount() == 1u);
    }
  }
}

}  // namespace
}  // namespace donner::editor
