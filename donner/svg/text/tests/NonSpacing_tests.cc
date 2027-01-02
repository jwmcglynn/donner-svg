#include "donner/svg/text/NonSpacing.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <hb.h>

#include <array>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace donner::svg {
namespace {

using ::testing::IsEmpty;
using ::testing::IsFalse;
using ::testing::IsTrue;
using ::testing::NotNull;

bool IsUnicodeMark(hb_unicode_general_category_t category) {
  return category == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK ||
         category == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK ||
         category == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK;
}

std::string FormatCodepoint(uint32_t codepoint) {
  std::ostringstream out;
  out << "U+" << std::uppercase << std::hex << std::setw(4) << std::setfill('0') << codepoint;
  return out.str();
}

std::string FormatCategoryViolation(uint32_t codepoint, hb_unicode_general_category_t category) {
  std::ostringstream out;
  out << FormatCodepoint(codepoint) << " (gc=" << static_cast<int>(category) << ")";
  return out.str();
}

TEST(NonSpacingTest, CombiningIntervalsContainOnlyUnicodeMarks) {
  hb_unicode_funcs_t* unicode = hb_unicode_funcs_get_default();
  ASSERT_THAT(unicode, NotNull());

  std::vector<std::string> nonMarks;
  uint32_t previousLast = 0;
  bool hasPrevious = false;
  for (const PositioningCodepointInterval& interval : kPositioningCombiningIntervals) {
    EXPECT_LE(interval.first, interval.last);
    if (hasPrevious) {
      EXPECT_LT(previousLast, interval.first);
    }
    previousLast = interval.last;
    hasPrevious = true;

    for (uint32_t cp = interval.first; cp <= interval.last; ++cp) {
      const hb_unicode_general_category_t category =
          hb_unicode_general_category(unicode, static_cast<hb_codepoint_t>(cp));
      if (!IsUnicodeMark(category) && category != HB_UNICODE_GENERAL_CATEGORY_UNASSIGNED) {
        nonMarks.push_back(FormatCategoryViolation(cp, category));
      }
    }
  }

  EXPECT_THAT(nonMarks, IsEmpty());

  constexpr std::array<PositioningCodepointInterval, 2> kSplitRanges = {{
      {0x0591, 0x05C7},
      {0x06D6, 0x06ED},
  }};
  std::vector<std::string> splitMismatches;
  for (const PositioningCodepointInterval& range : kSplitRanges) {
    for (uint32_t cp = range.first; cp <= range.last; ++cp) {
      const hb_unicode_general_category_t category =
          hb_unicode_general_category(unicode, static_cast<hb_codepoint_t>(cp));
      if (IsPositioningCombiningCodepoint(cp) != IsUnicodeMark(category)) {
        splitMismatches.push_back(FormatCategoryViolation(cp, category));
      }
    }
  }

  EXPECT_THAT(splitMismatches, IsEmpty());
}

TEST(NonSpacingTest, ExcludedSignsAreNotNonSpacingAndNeighboringMarksRemain) {
  for (const uint32_t nonMark :
       {0x05BEu, 0x05C0u, 0x05C3u, 0x05C6u, 0x06DDu, 0x06DEu, 0x06E5u, 0x06E6u, 0x06E9u}) {
    SCOPED_TRACE(FormatCodepoint(nonMark));
    EXPECT_THAT(IsPositioningCombiningCodepoint(nonMark), IsFalse());
    EXPECT_THAT(IsNonSpacingCodepoint(nonMark), IsFalse());
  }

  for (const uint32_t mark : {0x05BDu, 0x05BFu, 0x05C1u, 0x05C2u, 0x05C4u, 0x05C5u, 0x05C7u,
                              0x06DCu, 0x06DFu, 0x06E4u, 0x06E7u, 0x06E8u, 0x06EAu, 0x06EDu}) {
    SCOPED_TRACE(FormatCodepoint(mark));
    EXPECT_THAT(IsPositioningCombiningCodepoint(mark), IsTrue());
    EXPECT_THAT(IsNonSpacingCodepoint(mark), IsTrue());
  }
}

}  // namespace
}  // namespace donner::svg
