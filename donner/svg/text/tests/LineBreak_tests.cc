#include "donner/svg/text/LineBreak.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace donner::svg {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;

/// Splits \p text at each break opportunity, so a failure shows the affected characters.
std::vector<std::u32string> Segments(std::u32string_view text) {
  const std::vector<bool> opportunities = LineBreakOpportunities(text);
  std::vector<std::u32string> result;
  for (size_t index = 0; index < text.size(); ++index) {
    if (index == 0 || opportunities[index]) {
      result.emplace_back();
    }
    result.back().push_back(text[index]);
  }
  return result;
}

TEST(LineBreak, Unicode17ConformanceSubset) {
  std::ifstream input("donner/svg/text/tests/unicode/LineBreakTest.txt");
  ASSERT_THAT(input.is_open(), Eq(true));
  size_t cases = 0;
  for (std::string line; std::getline(input, line);) {
    std::istringstream tokens(line.substr(0, line.find('#')));
    std::string boundary;
    if (!(tokens >> boundary)) {
      continue;
    }
    SCOPED_TRACE(line);
    std::u32string text;
    std::vector<bool> expected;
    for (std::string codepoint; tokens >> codepoint;) {
      expected.push_back(boundary == "÷");
      text.push_back(static_cast<char32_t>(std::stoul(codepoint, nullptr, 16)));
      ASSERT_THAT(static_cast<bool>(tokens >> boundary), Eq(true));
    }
    EXPECT_THAT(LineBreakOpportunities(text), testing::ElementsAreArray(expected));
    ++cases;
  }
  EXPECT_THAT(cases, Eq(1991u));
}

TEST(LineBreak, EmptyAndSingleCharacterParagraphsHaveNoOpportunity) {
  EXPECT_THAT(LineBreakOpportunities(U""), IsEmpty());
  EXPECT_THAT(LineBreakOpportunities(U"a"), ElementsAre(false));
  EXPECT_THAT(LineBreakOpportunities(U"\u0301"), ElementsAre(false));
}

TEST(LineBreak, WordsBreakAfterSpaces) {
  EXPECT_THAT(Segments(U"one two  three "), ElementsAre(U"one ", U"two  ", U"three "));
}

TEST(LineBreak, IdeographsBreakBetweenCharacters) {
  EXPECT_THAT(Segments(U"漢字かな"), ElementsAre(U"漢", U"字", U"か", U"な"));
  EXPECT_THAT(Segments(U"한국"), ElementsAre(U"한", U"국"));
}

TEST(LineBreak, SupplementaryIdeographsBreakLikeOthers) {
  EXPECT_THAT(Segments(U"\U00020000字\U00030000"),
              ElementsAre(U"\U00020000", U"字", U"\U00030000"));
}

TEST(LineBreak, PunctuationStaysWithTheTextItBelongsTo) {
  EXPECT_THAT(Segments(U"漢字。漢、字"), ElementsAre(U"漢", U"字。", U"漢、", U"字"));
  EXPECT_THAT(Segments(U"漢「字」漢"), ElementsAre(U"漢", U"「字」", U"漢"));
  EXPECT_THAT(Segments(U"きゃー"), ElementsAre(U"きゃー"));
}

TEST(LineBreak, NonBreakingCharactersForbidBreaks) {
  EXPECT_THAT(Segments(U"漢\u00a0字"), ElementsAre(U"漢\u00a0字"));
  EXPECT_THAT(Segments(U"漢\u2060字"), ElementsAre(U"漢\u2060字"));
  EXPECT_THAT(Segments(U"漢\u200d字"), ElementsAre(U"漢\u200d字"));
  EXPECT_THAT(Segments(U"a\u202fb a\u2011b"), ElementsAre(U"a\u202fb ", U"a\u2011b"));
}

TEST(LineBreak, ZeroWidthSpaceAllowsABreakInsideAWord) {
  EXPECT_THAT(Segments(U"ab\u200bcd"), ElementsAre(U"ab\u200b", U"cd"));
}

TEST(LineBreak, CombiningMarksStayWithTheirBase) {
  EXPECT_THAT(Segments(U"か\u3099き\u3099"), ElementsAre(U"か\u3099", U"き\u3099"));
}

TEST(LineBreak, RegionalIndicatorsBreakBetweenPairs) {
  EXPECT_THAT(Segments(U"\U0001F1EF\U0001F1F5\U0001F1EB\U0001F1F7\U0001F1E9"),
              ElementsAre(U"\U0001F1EF\U0001F1F5", U"\U0001F1EB\U0001F1F7", U"\U0001F1E9"));
}

TEST(LineBreak, DictionaryScriptsAreUnbrokenWords) {
  EXPECT_THAT(Segments(U"ภาษาไทย ภาษา"), ElementsAre(U"ภาษาไทย ", U"ภาษา"));
}

TEST(DictionaryScriptOpportunities, SeparatesLettersWithTheirMarks) {
  EXPECT_THAT(DictionaryScriptOpportunities(U"ที่นี่"),
              ElementsAre(false, false, false, true, false, false));
  EXPECT_THAT(DictionaryScriptOpportunities(U"မာမ"), ElementsAre(false, false, true));
}

TEST(DictionaryScriptOpportunities, RequiresALetterOnBothSides) {
  EXPECT_THAT(DictionaryScriptOpportunities(U"aกb"), ElementsAre(false, false, false));
  EXPECT_THAT(DictionaryScriptOpportunities(U"ก ก"), ElementsAre(false, false, false));
  EXPECT_THAT(DictionaryScriptOpportunities(U"ก\u2060ก"), ElementsAre(false, false, false));
  EXPECT_THAT(DictionaryScriptOpportunities(U"ก\u200dก"), ElementsAre(false, false, false));
}

TEST(DictionaryScriptOpportunities, AcceptsEmptyText) {
  EXPECT_THAT(DictionaryScriptOpportunities(U""), IsEmpty());
}

TEST(NeverStartsLine, CoversHardBreaksZeroWidthSpaceAndWordJoiners) {
  for (const char32_t codepoint :
       {U'\n', U'\r', U'\x85', U'\u2028', U'\u2029', U'\u200b', U'\u2060', U'\ufeff'}) {
    EXPECT_TRUE(NeverStartsLine(codepoint)) << static_cast<uint32_t>(codepoint);
  }
  for (const char32_t codepoint : {U'a', U'!', U'/', U'\u00a0', U'\u3002', U'\U00020000'}) {
    EXPECT_FALSE(NeverStartsLine(codepoint)) << static_cast<uint32_t>(codepoint);
  }
}

}  // namespace
}  // namespace donner::svg
