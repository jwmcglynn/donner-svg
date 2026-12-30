#include "donner/svg/source/WorkingText.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <random>
#include <string>

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::Le;

constexpr std::size_t kPieceBytes = WorkingText::kPieceBytes;

std::string All(const WorkingText& text) {
  return text.slice(0, text.size());
}

/// A text of \p size bytes that is different at each place near another one.
std::string LongText(std::size_t size) {
  std::string result;
  for (std::size_t i = 0; result.size() < size; ++i) {
    result += std::to_string(i) + ",";
  }
  result.resize(size);
  return result;
}

TEST(WorkingText, StartsWithTheOriginal) {
  EXPECT_THAT(All(WorkingText()), Eq(""));
  EXPECT_THAT(All(WorkingText("")), Eq(""));
  const std::string original = LongText(3 * kPieceBytes + 5);
  const WorkingText text(original);
  EXPECT_THAT(text.size(), Eq(original.size()));
  EXPECT_THAT(All(text), Eq(original));
  EXPECT_THAT(text.bytesCopied(), Eq(0u));
}

TEST(WorkingText, AnEmptyTextCanGrow) {
  WorkingText text;
  text.replace(0, 0, "ac");
  text.replace(1, 0, "b");
  text.replace(3, 0, "d");
  EXPECT_THAT(All(text), Eq("abcd"));
  text.replace(0, 4, "");
  EXPECT_THAT(All(text), Eq(""));
  text.replace(0, 0, "e");
  EXPECT_THAT(All(text), Eq("e"));
}

TEST(WorkingText, SlicesAcrossPieces) {
  const std::string original = LongText(4 * kPieceBytes);
  const WorkingText text(original);
  EXPECT_THAT(text.slice(kPieceBytes - 2, 4), Eq(original.substr(kPieceBytes - 2, 4)));
  EXPECT_THAT(text.slice(10, 2 * kPieceBytes), Eq(original.substr(10, 2 * kPieceBytes)));
  EXPECT_THAT(text.slice(original.size(), 0), Eq(""));
}

/// Compares many changes at arbitrary places with a plain string.
TEST(WorkingText, MatchesAPlainStringAfterManyChanges) {
  std::mt19937 random(1);
  const std::string original = LongText(5 * kPieceBytes);
  std::string expected = original;
  WorkingText text(original);
  for (int i = 0; i < 300; ++i) {
    SCOPED_TRACE(i);
    const std::size_t start = random() % (expected.size() + 1);
    const std::size_t longest = i % 10 == 0 ? 2 * kPieceBytes : 100;
    const std::size_t length = std::min(random() % longest, expected.size() - start);
    const std::string newText = LongText(random() % (i % 7 == 0 ? 3 * kPieceBytes : 100));
    text.replace(start, length, newText);
    expected.replace(start, length, newText);
    ASSERT_THAT(text.size(), Eq(expected.size()));
    ASSERT_TRUE(All(text) == expected);
  }
}

TEST(WorkingText, AChangeCopiesOnlyTheBytesNearIt) {
  const std::string original = LongText(16 * kPieceBytes);
  WorkingText text(original);
  text.replace(kPieceBytes / 2, 1, "x");
  EXPECT_THAT(text.bytesCopied(), Le(2 * kPieceBytes));
}

}  // namespace
}  // namespace donner::svg::source
