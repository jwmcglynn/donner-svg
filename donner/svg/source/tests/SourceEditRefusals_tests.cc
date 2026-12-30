/// @file
/// Source edits that the document must not take: text that is not valid UTF-8 or not allowed in
/// XML, edits for an old text, and ranges that do not exist.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Not;

template <typename Param>
std::string PairName(const testing::TestParamInfo<Param>& info) {
  return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
}

/// A place where text can be typed.
struct Place {
  std::string name;
  std::string needle;  ///< Text that the typed text replaces.
  std::string before;  ///< Text in front of the typed text.
  std::string after;   ///< Text behind the typed text.

  friend std::ostream& operator<<(std::ostream& os, const Place& param) { return os << param.name; }
};

struct TypedText {
  std::string name;
  std::string text;

  friend std::ostream& operator<<(std::ostream& os, const TypedText& param) {
    return os << param.name;
  }
};

std::string Source() {
  return "<!--start-->" + InSvg(
                              "<rect class=\"value\"/><text>words</text><!--comment-->"
                              "<style><![CDATA[a{}]]></style><?p data?><circle/>");
}

const std::vector<Place>& Places() {
  static const std::vector<Place> kPlaces = {
      {"AttributeValue", "value", "", ""},
      {"NewAttribute", "/><text", " id=\"", "\"/><text"},
      {"Text", "words", "", ""},
      {"Comment", "comment", "", ""},
      {"CData", "a{}", "/*", "*/"},
      {"ProcessingInstruction", "data", "", ""},
      {"NewElement", "<circle/>", "<text>", "</text>"},
      {"CommentBeforeTheRoot", "start", "", ""},
  };
  return kPlaces;
}

using TypedParam = std::tuple<Place, TypedText>;

class InvalidTextTest : public testing::TestWithParam<TypedParam> {};

/// The document never gets the text. Valid text at the same place is accepted afterwards.
TEST_P(InvalidTextTest, NeverReachesTheDocument) {
  const auto& [place, typed] = GetParam();
  SourceView view = OpenView(Source());
  const ViewState before = StateOf(view);
  const std::string invalid = place.before + typed.text + place.after;

  EXPECT_THAT(ApplyToPane(view, {place.needle, invalid}), Not(IsAccepted()));

  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(view.document().handle()->revision(), Eq(before.revision));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));

  const std::string& present = view.hasDrafts() ? invalid : place.needle;
  EXPECT_THAT(ApplyToPane(view, {present, place.before + "ok" + place.after}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, before.revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    All, InvalidTextTest,
    testing::Combine(
        testing::ValuesIn(Places()),
        testing::Values(
            TypedText{"Zero", std::string(1, '\0')}, TypedText{"ControlCharacter", "\x01"},
            TypedText{"VerticalTab", "\x0B"}, TypedText{"ContinuationOnly", "\x80"},
            TypedText{"InvalidFirstByte", "\xF8"}, TypedText{"OneOfTwoBytes", "\xC3"},
            TypedText{"LetterInsteadOfSecondByte", "\xC3y"},
            TypedText{"TwoOfThreeBytes", "\xE2\x82"}, TypedText{"ThreeOfFourBytes", "\xF0\x9F\x98"},
            TypedText{"TwoBytesForASlash", "\xC0\xAF"},
            TypedText{"ThreeBytesForASlash", "\xE0\x80\xAF"},
            TypedText{"FourBytesForASlash", "\xF0\x80\x80\xAF"},
            TypedText{"AboveTheLastCodePoint", "\xF4\x90\x80\x80"},
            TypedText{"Surrogate", "\xED\xA0\x80"}, TypedText{"NoncharacterFffe", "\xEF\xBF\xBE"},
            TypedText{"NoncharacterFfff", "\xEF\xBF\xBF"})),
    PairName<TypedParam>);

class ValidTextTest : public testing::TestWithParam<TypedParam> {};

TEST_P(ValidTextTest, ReachesTheDocument) {
  const auto& [place, typed] = GetParam();
  SourceView view = OpenView(Source());
  const std::uint64_t revision = view.document().handle()->revision();
  const std::string expected =
      ApplyToText(Source(), {place.needle, place.before + typed.text + place.after});

  EXPECT_THAT(ApplyToPane(view, {place.needle, place.before + typed.text + place.after}),
              IsAccepted());

  EXPECT_THAT(view.sourceText(), Eq(expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    All, ValidTextTest,
    testing::Combine(testing::ValuesIn(Places()),
                     testing::Values(TypedText{"Tab", "a\tb"}, TypedText{"LineFeed", "a\nb"},
                                     TypedText{"CarriageReturn", "a\rb"},
                                     TypedText{"TwoBytes", "\xC3\xA9"},
                                     TypedText{"ThreeBytes", "\xE2\x82\xAC"},
                                     TypedText{"FourBytes", "\xF0\x9F\x98\x80"})),
    PairName<TypedParam>);

/// An edit whose start or end is inside a character.
struct CutCase {
  std::string name;
  std::string character;
  std::size_t start = 0;  ///< Offset from the start of the character.
  std::size_t end = 0;    ///< Offset from the start of the character.
  std::string replacement;

  friend std::ostream& operator<<(std::ostream& os, const CutCase& param) {
    return os << param.name;
  }
};

class EditInsideACharacterTest : public testing::TestWithParam<CutCase> {};

TEST_P(EditInsideACharacterTest, NeverReachesTheDocument) {
  const CutCase& param = GetParam();
  const std::string source = InSvg("<text>a" + param.character + "z</text>");
  SourceView view = OpenView(source);
  const ViewState before = StateOf(view);
  const std::size_t start = source.find(param.character) + param.start;
  const std::string removed = param.character.substr(param.start, param.end - param.start);

  const SourceEditResult result = view.applyEdit(SourceEdit{
      .start = start,
      .end = start + removed.size(),
      .replacement = param.replacement,
      .expectedVersion = view.sourceVersion(),
  });

  EXPECT_THAT(result, Not(IsAccepted()));
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));

  if (view.hasDrafts()) {
    (void)view.applyEdit(SourceEdit{
        .start = start,
        .end = start + param.replacement.size(),
        .replacement = removed,
        .expectedVersion = view.sourceVersion(),
    });
  }
  EXPECT_THAT(view.paneText(), Eq(source));
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {param.character, "\xF0\x9F\x99\x82"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, before.revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Cuts, EditInsideACharacterTest,
    testing::Values(CutCase{"FirstOfTwoBytesRemoved", "\xC3\xA9", 0, 1, ""},
                    CutCase{"SecondOfTwoBytesRemoved", "\xC3\xA9", 1, 2, ""},
                    CutCase{"LetterBetweenTwoBytes", "\xC3\xA9", 1, 1, "x"},
                    CutCase{"MiddleOfThreeBytesRemoved", "\xE2\x82\xAC", 1, 2, ""},
                    CutCase{"LastOfThreeBytesReplaced", "\xE2\x82\xAC", 2, 3, "x"},
                    CutCase{"LastTwoOfFourBytesRemoved", "\xF0\x9F\x98\x80", 2, 4, ""}),
    [](const testing::TestParamInfo<CutCase>& info) { return info.param.name; });

/// Which version an edit was made for. A new view has version 0, which is a version like others.
struct VersionCase {
  std::string name;
  /// @param opened Version of the view when it was opened.
  /// @param current Version of the view now.
  std::uint64_t (*version)(std::uint64_t opened, std::uint64_t current);

  friend std::ostream& operator<<(std::ostream& os, const VersionCase& param) {
    return os << param.name;
  }
};

class EditForAnotherVersionTest : public testing::TestWithParam<VersionCase> {};

TEST_P(EditForAnotherVersionTest, ChangesNothing) {
  SourceView view = OpenView(Source());
  const std::uint64_t opened = view.sourceVersion();
  EXPECT_THAT(ApplyToPane(view, {"value", "other"}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"words", "more words"}), IsAccepted());
  EXPECT_THAT(view.sourceVersion(), testing::Gt(opened));
  const ViewState before = StateOf(view);

  const SourceEditResult result = view.applyEdit(SourceEdit{
      .start = 0,
      .end = 0,
      .replacement = " ",
      .expectedVersion = GetParam().version(opened, view.sourceVersion()),
  });

  EXPECT_TRUE(result.refused);
  EXPECT_THAT(result, Not(IsAccepted()));
  EXPECT_THAT(StateOf(view), Eq(before));
}

INSTANTIATE_TEST_SUITE_P(
    Versions, EditForAnotherVersionTest,
    testing::Values(VersionCase{"FirstVersion",
                                [](std::uint64_t opened, std::uint64_t) { return opened; }},
                    VersionCase{"LastVersion",
                                [](std::uint64_t, std::uint64_t current) { return current - 1; }},
                    VersionCase{"NextVersion",
                                [](std::uint64_t, std::uint64_t current) { return current + 1; }}),
    [](const testing::TestParamInfo<VersionCase>& info) { return info.param.name; });

/// An edit that names no version applies to the current text.
TEST(SourceEditRefusals, EditWithoutAVersionIsAccepted) {
  SourceView view = OpenView(Source());
  EXPECT_THAT(ApplyToPane(view, {"value", "other"}), IsAccepted());
  const std::size_t start = view.paneText().find("words");
  EXPECT_THAT(view.applyEdit(SourceEdit{.start = start, .end = start + 5, .replacement = "text"}),
              IsAccepted());
  EXPECT_THAT(view.sourceText(),
              Eq(ApplyToText(ApplyToText(Source(), {"value", "other"}), {"words", "text"})));
}

/// A range that is not in the text.
struct RangeCase {
  std::string name;
  /// @param size Size of the text of the source pane.
  std::pair<std::size_t, std::size_t> (*range)(std::size_t size);

  friend std::ostream& operator<<(std::ostream& os, const RangeCase& param) {
    return os << param.name;
  }
};

using RangeParam = std::tuple<RangeCase, bool>;

class InvalidRangeTest : public testing::TestWithParam<RangeParam> {};

/// The range is one of the source pane, whose size differs from that of the document with a draft.
TEST_P(InvalidRangeTest, ChangesNothing) {
  const auto& [param, withDraft] = GetParam();
  SourceView view = OpenView(Source());
  if (withDraft) {
    EXPECT_THAT(ApplyToPane(view, {"<circle/>", "<circle"}), IsSyntaxDraft());
  }
  const ViewState before = StateOf(view);
  const auto [start, end] = param.range(view.paneText().size());

  const SourceEditResult result = view.applyEdit(SourceEdit{
      .start = start,
      .end = end,
      .replacement = "x",
      .expectedVersion = view.sourceVersion(),
  });

  EXPECT_TRUE(result.refused);
  EXPECT_THAT(result, Not(IsAccepted()));
  EXPECT_THAT(StateOf(view), Eq(before));
}

INSTANTIATE_TEST_SUITE_P(
    Ranges, InvalidRangeTest,
    testing::Combine(
        testing::Values(RangeCase{"EndBeforeStart",
                                  [](std::size_t) {
                                    return std::pair<std::size_t, std::size_t>(3, 1);
                                  }},
                        RangeCase{"EndBehindTheText",
                                  [](std::size_t size) {
                                    return std::pair<std::size_t, std::size_t>(0, size + 1);
                                  }},
                        RangeCase{"StartBehindTheText",
                                  [](std::size_t size) { return std::pair(size + 1, size + 1); }},
                        RangeCase{"LargestEnd",
                                  [](std::size_t) {
                                    return std::pair<std::size_t, std::size_t>(
                                        1, std::numeric_limits<std::size_t>::max());
                                  }}),
        testing::Bool()),
    [](const testing::TestParamInfo<RangeParam>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_WithDraft" : "_NoDraft");
    });

}  // namespace
}  // namespace donner::svg::source
