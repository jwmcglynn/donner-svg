/// @file
/// Typing and deleting in the source pane. After every step the document has the text if and only
/// if the text can be opened, and then equals a newly opened document.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

std::string Repeat(std::string_view text, int count) {
  std::string result;
  for (int i = 0; i < count; ++i) {
    result += text;
  }
  return result;
}

/// Everything that is wrong with \p view, whose pane must show \p text.
std::vector<std::string> Problems(SourceView& view, const std::string& text) {
  if (view.paneText() != text) {
    return {"the pane has another text: " + view.paneText()};
  }
  const std::optional<ParseDiagnostic> error = OpenError(text);
  if (error && !view.hasDrafts()) {
    return {"no draft, but the text does not open: " + error->reason.str()};
  }
  std::vector<std::string> problems = DifferencesInNodes(view);
  if (!error) {
    std::ranges::move(DifferencesInContent(view), std::back_inserter(problems));
  }
  return problems;
}

/// Replaces bytes of the source pane.
struct ByteEdit {
  std::size_t start = 0;
  std::size_t end = 0;
  std::string replacement;
};

/// Apply \p edit to \p view and check the result.
void ApplyAndCheck(SourceView& view, const ByteEdit& edit) {
  std::string text = view.paneText();
  text.replace(edit.start, edit.end - edit.start, edit.replacement);
  (void)view.applyEdit(
      SourceEdit{.start = edit.start, .end = edit.end, .replacement = edit.replacement});
  EXPECT_THAT(Problems(view, text), IsEmpty()) << text;
}

struct TypedCase {
  std::string name;
  std::string before;
  std::string typed;
  std::string after;

  friend std::ostream& operator<<(std::ostream& os, const TypedCase& param) {
    return os << param.name;
  }
};

class TypedTextTest : public testing::TestWithParam<TypedCase> {
protected:
  /// Type the bytes of the text from \p from on, one at a time.
  void type(SourceView& view, std::size_t start, std::size_t from) {
    const std::string& typed = GetParam().typed;
    for (std::size_t i = from; i < typed.size(); ++i) {
      ApplyAndCheck(view, {start + i, start + i, typed.substr(i, 1)});
    }
  }
};

TEST_P(TypedTextTest, IsReadAtEveryStep) {
  const std::string source = InSvg(GetParam().before + GetParam().after);
  const std::size_t start = InSvg(GetParam().before).size() - std::string_view("</svg>").size();
  const std::string& typed = GetParam().typed;
  SourceView view = OpenView(source);
  type(view, start, 0);
  // Delete one byte more in each round, and type the text again.
  for (std::size_t kept = typed.size(); kept > 0; --kept) {
    SCOPED_TRACE(kept - 1);
    for (std::size_t i = typed.size(); i >= kept; --i) {
      ApplyAndCheck(view, {start + i - 1, start + i, ""});
    }
    type(view, start, kept - 1);
  }
  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().before + typed + GetParam().after)));
}

INSTANTIATE_TEST_SUITE_P(
    Texts, TypedTextTest,
    testing::Values(TypedCase{"ElementInGroupBeforeLineBreak", "<g>", "<rect/>", "\n  </g>"},
                    TypedCase{"ElementBetweenLineBreaks", "<g>\n  ", "<rect x='1'/>", "\n</g>"},
                    TypedCase{"ElementBehindLineBreak", "<g>\n  ", "<rect/>", "</g>"},
                    TypedCase{"ElementInEmptyGroup", "<g>", "<rect/>", "</g>"},
                    TypedCase{"ElementInEmptyRoot", "", "<rect/>", ""},
                    TypedCase{"ElementBehindElement", "<rect/>", "<circle/>", ""},
                    TypedCase{"ElementBehindComment", "<!--c-->", "<rect/>", ""},
                    TypedCase{"ElementInRootBetweenLineBreaks", "\n", "<rect/>", "\n<g/>\n"},
                    TypedCase{"SpanInText", "<text>a", "<tspan x='>'>c</tspan>", "d</text>"},
                    TypedCase{"CDataInText", "<text>a", "<![CDATA[<b/>]]>", "d</text>"},
                    TypedCase{"CommentInText", "<text>a", "<!--c-->", "d</text>"},
                    TypedCase{"InstructionInText", "<text>a", "<?p c?>", "d</text>"},
                    TypedCase{"ReferencesInText", "<text>a", "&amp;<b/>&lt;", "d</text>"},
                    TypedCase{"TextBetweenElements", "<text>a<b/>", "c<d/>", "<e/>f</text>"},
                    TypedCase{"TextInEmptyText", "<text>", "hello", "</text>"},
                    TypedCase{"TextInFrontOfText", "<text>", "c", "ab</text>"},
                    TypedCase{"TextBehindText", "<text>ab", "c", "</text>"},
                    TypedCase{"WhitespaceInText", "<text>a", " \n ", "b</text>"},
                    TypedCase{"Title", "<title>", "new", "</title>"},
                    TypedCase{"Description", "<desc>", "new", "</desc>"},
                    TypedCase{"Metadata", "<metadata>", "new", "</metadata>"},
                    TypedCase{"Stylesheet", "<style>", "a{fill:red}", "</style><a/>"},
                    TypedCase{"Attribute", "<rect", " x='1'", "/>"},
                    TypedCase{"AttributeOfAParent", "<g", " id='1'", "><rect/>text</g>"}),
    [](const testing::TestParamInfo<TypedCase>& info) { return info.param.name; });

struct StepsCase {
  std::string name;
  std::string content;  ///< Has an element with the ID `e`, which stays the same.
  std::vector<TextEdit> steps;

  friend std::ostream& operator<<(std::ostream& os, const StepsCase& param) {
    return os << param.name;
  }
};

using StepsParam = std::tuple<StepsCase, bool>;

class EditStepsTest : public testing::TestWithParam<StepsParam> {};

/// The second parameter tells whether an edit leaves out the end that is the same in both texts,
/// as the editor does.
TEST_P(EditStepsTest, AreReadAndTheElementCanBeChanged) {
  const auto& [param, onlyDifference] = GetParam();
  SourceView view = OpenView(InSvg(param.content));
  const SVGElement element = Find(view.document(), "#e");

  for (const TextEdit& step : param.steps) {
    const std::size_t start = view.paneText().find(step.needle);
    ASSERT_THAT(start, testing::Ne(std::string::npos)) << step.needle;
    std::size_t oldSize = step.needle.size();
    std::string replacement = step.replacement;
    while (onlyDifference && oldSize > 0 && !replacement.empty() &&
           step.needle[oldSize - 1] == replacement.back()) {
      --oldSize;
      replacement.pop_back();
    }
    ApplyAndCheck(view, {start, start + oldSize, replacement});
  }

  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.document().querySelector("#e"), Optional(IsElement(element)));
  EXPECT_THAT(SVGElement(element).setAttribute("k", "3"), Succeeds());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Steps, EditStepsTest,
    testing::Combine(
        testing::Values(
            StepsCase{"ContentWithTagEnd", "<g id='e'/>", {{"/>", "><rect/></g>"}}},
            StepsCase{"AttributeAndContentWithTagEnd",
                      "<g id='e'/><b/>",
                      {{"/>", " c='2'><rect/>text</g>"}}},
            StepsCase{"SiblingWithTagEnd", "<g id='e'/><b/>", {{"/>", "/><rect/>"}}},
            StepsCase{"ElementBehindTagEnd", "<g id='e'><a/></g>", {{"><a", "><rect/><a"}}},
            StepsCase{
                "ElementBetweenTagEndAndText", "<g id='e'>text</g>", {{">text", "><rect/>text"}}},
            StepsCase{"TextWithTagEnd", "<g id='e'>text</g>", {{">text", ">more text"}}},
            StepsCase{"TextBehindElement", "<g id='e'/>", {{"/>", "/>text"}}},
            StepsCase{"SpaceInsteadOfAttribute", "<g id='e' x='1'/>", {{" x='1'/>", "/> "}}},
            StepsCase{"ClosingTagTypedLater",
                      "<g id='e'/>",
                      {{"/>", "><rect/>"}, {"<rect/>", "<rect/></g>"}}},
            StepsCase{"ClosingTagTypedBehindMoreElements",
                      "<g id='e'/><b/><c/><d/>",
                      {{"'e'/", "'e'"}, {"<d/>", "<d/></g>"}}},
            StepsCase{"ClosingTagOfAParentTypedBehindMoreElements",
                      "<g id='e'><b/></g><c/><d/><path/>",
                      {{"</g>", ""}, {"<path/>", "<path/></g>"}}},
            StepsCase{"ClosingTagAndTheSameElementTypedBehindMoreElements",
                      "<g id='e'/><b/><c/><d/>",
                      {{"'e'/", "'e'"}, {"<d/>", "<d/></g><b/>"}}},
            StepsCase{"CommentTypedAroundMoreElements",
                      "<g id='e'/><b/><c/><d/>",
                      {{"<b/>", "<!--<b/>"}, {"<d/>", "<d/>&#;-->"}}},
            StepsCase{"CDataTypedAroundMoreElements",
                      "<g id='e'/><b/><c/><d/>",
                      {{"<b/>", "<![CDATA[<b/>"}, {"<d/>", "<d/>&#;]]>"}}},
            StepsCase{"ElementTypedAroundMoreElements",
                      "<g id='e'/><b/><c/><d/>",
                      {{"<b/>", "<w><b/>"}, {"<d/>", "<d/></w>"}}},
            StepsCase{"TagRepairedInFrontOfContent",
                      "<g id='e'/>",
                      {{"/>", " a><rect/></g>"}, {" a>", " a='1'>"}}},
            StepsCase{"ContentThenTextThenElement",
                      "<g id='e' a='1'/>",
                      {{"/>", "><rect/></g>"}, {"<rect/>", "text<rect/>"}, {"</g>", "<b/></g>"}}},
            StepsCase{
                "ExtraTagEndOfEmptyElement", "<g id='e' y='2'/>", {{" y", "> y"}, {"> y", " y"}}},
            StepsCase{"ExtraTagEndOfElementWithChild",
                      "<g id='e' y='2'><a/></g>",
                      {{" y", "> y"}, {"> y", " y"}}},
            StepsCase{"ExtraTagEndOfElementWithText",
                      "<g id='e' y='2'>text</g>",
                      {{" y", "> y"}, {"> y", " y"}}},
            StepsCase{"TagEndRetypedThenExtraTagEnd",
                      "<g id='e' y='2'>text</g>",
                      {{">text", "text"}, {"'2'text", "'2'>text"}, {" y", "> y"}, {"> y", " y"}}},
            StepsCase{"QuoteRetypedBeforeATagEndInAValue",
                      "<g id='e' b='1' a='x>y'/>",
                      {{"'1'", "'1"}, {"'1 a", "'1' a"}}},
            StepsCase{"QuoteRemovedThatTheContentHas",
                      "<g id='e' x=\"1\"><a/>\">text</g>",
                      {{"\"1\"", "\"1"}, {"\"1", "\"1\""}}},
            StepsCase{"ApostropheRemovedThatTheContentHas",
                      "<g id='e' x='1'><a/>'>text</g>",
                      {{"'1'", "'1"}, {"'1", "'1'"}}},
            StepsCase{"QuoteRetypedBehindATagEnd",
                      "<g id='e' a='x>'/>",
                      {{"x>'", "x>"}, {"x>/", "x>'/"}}},
            StepsCase{"TagEndRemovedAndRetyped",
                      "<g id='e' a='1'/>",
                      {{"'1'/>", "'1'/"}, {"'1'/", "'1'/>"}}},
            StepsCase{"AttributeBehindTagEndInDoubleQuotes",
                      "<g id='e' a=\"a>b\" fill='red'/>",
                      {{" fill='red'", " stroke='blue'"}}},
            StepsCase{"AttributeBehindTagEndInSingleQuotes",
                      "<g id='e' a='a>b' fill='red'/>",
                      {{" fill='red'", " stroke='blue'"}}},
            StepsCase{"AcrossTwoAttributes",
                      "<g id='e' fill='red' stroke='blue'/>",
                      {{"ed' stroke='blue", "ed' opacity='0.5"}}},
            StepsCase{"RemovedAttribute", "<g id='e' fill='red' x='1'/>", {{"fill='red'", ""}}},
            StepsCase{"RenamedAttribute", "<g id='e' fill='red'/>", {{"fill", "stroke"}}},
            StepsCase{"TextReplacedByElement",
                      "<text id='e'>hello world</text>",
                      {{"world", "<tspan/>"}}},
            StepsCase{"TextRemovedAndTyped",
                      "<text id='e'>hello</text>",
                      {{"hello", ""}, {"</text>", "o</text>"}, {"o</text>", "no</text>"}}},
            StepsCase{"TextRemovedBeforeAnElement",
                      "<text id='e'>hello<b/></text>",
                      {{"hello", ""}, {"<b/>", "o<b/>"}, {"o<b/>", "no<b/>"}}},
            StepsCase{"TagsTypedInTwoTexts",
                      "<g id='e'>a<b/>c</g>",
                      {{"a<b/>", "a<w><b/>"}, {"<b/>c", "<b/></w>c"}}},
            StepsCase{"TextsNextToABrokenTag",
                      "<g id='e'>a<b x='1'/>ce</g>",
                      {{"'1'", "'1"}, {">a", ">za"}, {"ce", "cde"}, {"'1", "'1'"}}},
            StepsCase{"TextThatDoesNotParseInTwoPlaces",
                      "<g id='e'>ab</g>",
                      {{"ab", "&#;ab"}, {"ab", "ab<"}, {"ab<", "ab"}, {"&#;", ""}}},
            StepsCase{"TwoInsertionsAtTheSamePlace",
                      "<g id='e'></g>",
                      {{"'e'>", "'e'><b/>"}, {"'e'>", "'e'><a/>"}}},
            StepsCase{"WhitespaceOfRootAndNestedSvg",
                      "\n<g id='e'/><svg>\t<rect/></svg>",
                      {{"\n", "  "}, {"\t", "  "}}},
            StepsCase{
                "SplitBehindComment", "<g id='e'/><a>x<!--c-->@</a>", {{"@", "y</a><b/><a>z"}}},
            StepsCase{
                "SplitBehindCData", "<g id='e'/><a>x<![CDATA[c]]>@</a>", {{"@", "y</a><b/><a>z"}}},
            StepsCase{
                "SplitBehindInstruction", "<g id='e'/><a>x<?c d?>@</a>", {{"@", "y</a><b/><a>z"}}},
            StepsCase{"SplitBehindElement", "<g id='e'/><a>x<c/>@</a>", {{"@", "y</a><b/><a>z"}}}),
        testing::Bool()),
    [](const testing::TestParamInfo<StepsParam>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_OnlyDifference" : "_All");
    });

struct PlaceCase {
  std::string name;
  std::string content;

  friend std::ostream& operator<<(std::ostream& os, const PlaceCase& param) {
    return os << param.name;
  }
};

/// The second parameter is text that does not parse.
class EditNextToTypedTextTest : public testing::TestWithParam<std::tuple<PlaceCase, std::string>> {
protected:
  const std::string source_ = InSvg(std::get<0>(GetParam()).content);
  const std::string& broken_ = std::get<1>(GetParam());

  /// The edits that touch \ref broken_ at \p place, or the byte in front of it or behind it.
  std::vector<ByteEdit> edits(std::size_t place) const {
    const std::size_t end = place + broken_.size();
    return {{place, place, "x"},      {end, end, "x"},     {place - 1, place, ""},
            {end, end + 1, ""},       {place, place, "&"}, {place - 1, place - 1, "x"},
            {end + 1, end + 1, "x"},  {place, end, ""},    {place - 1, end, ""},
            {place, place, "<path/>"}};
  }
};

/// The text is inserted between any two bytes, without replacing any, and then edited next to it.
TEST_P(EditNextToTypedTextTest, KeepsAllBytes) {
  const std::size_t first = InSvg("").size() - std::string_view("</svg>").size();
  const std::size_t last = source_.size() - std::string_view("</svg>").size();
  std::vector<std::string> problems;
  for (std::size_t place = first; place <= last; ++place) {
    for (const ByteEdit& edit : edits(place)) {
      SourceView view = OpenView(source_);
      std::string text = source_;
      text.insert(place, broken_);
      (void)view.applyEdit(SourceEdit{.start = place, .end = place, .replacement = broken_});
      const std::string before = text;
      text.replace(edit.start, edit.end - edit.start, edit.replacement);
      (void)view.applyEdit(
          SourceEdit{.start = edit.start, .end = edit.end, .replacement = edit.replacement});
      for (const std::string& problem : Problems(view, text)) {
        problems.push_back(before + " -> " + text + ": " + problem);
      }
    }
  }
  // A few are enough to find the cause.
  const std::size_t count = problems.size();
  problems.resize(std::min<std::size_t>(count, 10));
  EXPECT_THAT(problems, IsEmpty()) << count << " problems";
}

INSTANTIATE_TEST_SUITE_P(
    Places, EditNextToTypedTextTest,
    testing::Combine(testing::Values(PlaceCase{"Text", "<text>ab</text>"},
                                     PlaceCase{"EmptyElement", "<g></g>"},
                                     PlaceCase{"Siblings", "<g><a/>b<c/></g>"},
                                     PlaceCase{"Attributes", "<g a='1' b='2'/>"}),
                     testing::Values("<", "&")),
    [](const testing::TestParamInfo<EditNextToTypedTextTest::ParamType>& info) {
      return std::get<0>(info.param).name +
             (std::get<1>(info.param) == "<" ? "_TagStart" : "_Reference");
    });

struct RootCase {
  std::string name;
  std::string source;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const RootCase& param) {
    return os << param.name;
  }
};

class RootContentTest : public testing::TestWithParam<RootCase> {};

TEST_P(RootContentTest, IsReadWithTheTagEnd) {
  SourceView view = OpenView(GetParam().source);
  const SVGElement root = view.document().svgElement();
  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, RootContentTest,
    testing::Values(
        RootCase{"SelfClosingRoot",
                 "<svg xmlns='http://www.w3.org/2000/svg'/>",
                 {"/>", "><rect/></svg>"}},
        RootCase{"RootBecomesSelfClosing",
                 "<svg xmlns='http://www.w3.org/2000/svg'><rect/></svg>",
                 {"><rect/></svg>", "/>"}},
        RootCase{"FirstChildWithTheTagEnd",
                 "<svg xmlns='http://www.w3.org/2000/svg'><a/></svg>",
                 {"svg'>", "svg'><rect/>"}},
        RootCase{"FirstChildRemovedWithTheTagEnd",
                 "<svg xmlns='http://www.w3.org/2000/svg'><g/><a/></svg>",
                 {"svg'><g/>", "svg'>"}},
        RootCase{"ChildInFrontOfManyChildren",
                 "<svg xmlns='http://www.w3.org/2000/svg'>" + Repeat("<a/>", 200) + "</svg>",
                 {"svg'>", "svg'><rect/>"}},
        RootCase{"FirstOfManyChildrenRemoved",
                 "<svg xmlns='http://www.w3.org/2000/svg'>" + Repeat("<a/>", 200) + "</svg>",
                 {"svg'><a/><a/>", "svg'>"}},
        RootCase{"ChildFromAnEntity",
                 "<!DOCTYPE svg [<!ENTITY e '<rect/>'>]>"
                 "<svg xmlns='http://www.w3.org/2000/svg'><a/></svg>",
                 {"svg'>", "svg'>&e;"}}),
    [](const testing::TestParamInfo<RootCase>& info) { return info.param.name; });

struct RootStepsCase {
  std::string name;
  std::string source;
  std::vector<TextEdit> steps;

  friend std::ostream& operator<<(std::ostream& os, const RootStepsCase& param) {
    return os << param.name;
  }
};

class RootTagStepsTest : public testing::TestWithParam<RootStepsCase> {};

/// The root element stays the same object.
TEST_P(RootTagStepsTest, AreReadAtEveryStep) {
  SourceView view = OpenView(GetParam().source);
  const SVGElement root = view.document().svgElement();
  for (const TextEdit& step : GetParam().steps) {
    const std::size_t start = view.paneText().find(step.needle);
    ASSERT_THAT(start, testing::Ne(std::string::npos)) << step.needle;
    ApplyAndCheck(view, {start, start + step.needle.size(), step.replacement});
    EXPECT_THAT(view.document().svgElement(), IsElement(root));
  }
}

INSTANTIATE_TEST_SUITE_P(
    ContentWithTheTagEnd, RootTagStepsTest,
    testing::Values(RootStepsCase{"FirstChildRemovedBehindABrokenAttribute",
                                  "<svg xmlns='http://www.w3.org/2000/svg'><g/><a/></svg>",
                                  {{"xmlns=", "xmlns"}, {"><g/", ""}, {"xmlns", "xmlns="}}},
                    RootStepsCase{"OnlyChildRemovedBehindABrokenAttribute",
                                  "<svg xmlns='http://www.w3.org/2000/svg'><g/></svg>",
                                  {{"xmlns=", "xmlns"}, {"><g/", ""}, {"xmlns", "xmlns="}}},
                    RootStepsCase{"FirstOfTwoTagEndsRemoved",
                                  InSvg("<g/>"),
                                  {{"svg\">", "svg\">>"}, {"svg\">", "svg\""}}},
                    RootStepsCase{"FirstOfTwoTagEndsRemovedInFrontOfText",
                                  InSvg("some words<g/>"),
                                  {{"svg\">", "svg\">>"}, {"svg\">", "svg\""}}},
                    RootStepsCase{"FirstOfTwoTagEndsRemovedInFrontOfAComment",
                                  InSvg("a<!--c-->b<g/>"),
                                  {{"svg\">", "svg\">>"}, {"svg\">", "svg\""}}},
                    RootStepsCase{"TagEndInFrontOfAnAttribute",
                                  "<svg xmlns=\"http://www.w3.org/2000/svg\" x=\"1\"><g/></svg>",
                                  {{"svg\"", "svg\">"}, {"svg\">", "svg\""}}},
                    RootStepsCase{"TagEndInFrontOfAnAttributeAndText",
                                  "<svg xmlns=\"http://www.w3.org/2000/svg\" x=\"1\">text</svg>",
                                  {{"svg\"", "svg\">"}, {"svg\">", "svg\""}}},
                    RootStepsCase{"QuoteRemovedThatTheContentHas",
                                  "<svg xmlns=\"http://www.w3.org/2000/svg\" x=\"1\"><g/>\"></svg>",
                                  {{"x=\"1\"", "x=\"1"}, {"x=\"1", "x=\"1\""}}},
                    RootStepsCase{"ApostropheRemovedThatTheContentHas",
                                  "<svg xmlns='http://www.w3.org/2000/svg' x='1'><g/>'></svg>",
                                  {{"x='1'", "x='1"}, {"x='1", "x='1'"}}},
                    RootStepsCase{"CommentTypedThatTheContentEnds",
                                  InSvg("<g/><a/>--><b/>"),
                                  {{"svg\">", "svg\"><!--"}, {"<!--", ""}}}),
    [](const testing::TestParamInfo<RootStepsCase>& info) { return info.param.name; });

/// Without the SVG namespace on the root element, the text cannot be opened.
class RootNamespaceEditTest : public testing::TestWithParam<RootCase> {};

TEST_P(RootNamespaceEditTest, IsADraftUntilItIsUndone) {
  const auto& [name, source, edit] = GetParam();
  ASSERT_THAT(OpenError(ApplyToText(source, edit)), testing::Ne(std::nullopt));
  SourceView view = OpenView(source);
  const ViewState before = StateOf(view);

  EXPECT_THAT(ApplyToPane(view, edit), IsSyntaxDraft());
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(view.document().handle()->revision(), Eq(before.revision));

  const std::size_t start = source.find(edit.needle);
  EXPECT_THAT(
      view.applyEdit(SourceEdit{
          .start = start, .end = start + edit.replacement.size(), .replacement = edit.needle}),
      IsAccepted());
  EXPECT_THAT(view.paneText(), Eq(source));
  EXPECT_THAT(view.document().handle()->revision(), Eq(before.revision));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, RootNamespaceEditTest,
    testing::Values(
        RootCase{"Removed", InSvg("<g/>"), {" xmlns=\"http://www.w3.org/2000/svg\"", ""}},
        RootCase{"Renamed", InSvg("<g/>"), {"xmlns=", "xmln="}},
        RootCase{"Empty", InSvg("<g/>"), {"http://www.w3.org/2000/svg", ""}},
        RootCase{"PrefixRemoved",
                 "<s:svg xmlns:s='http://www.w3.org/2000/svg'><s:g/></s:svg>",
                 {" xmlns:s='http://www.w3.org/2000/svg'", ""}},
        RootCase{"PrefixRenamed",
                 "<s:svg xmlns:s='http://www.w3.org/2000/svg'><s:g/></s:svg>",
                 {"xmlns:s=", "xmlns:t="}}),
    [](const testing::TestParamInfo<RootCase>& info) { return info.param.name; });

/// Inline SVG needs no declaration. The parser adds it to the element, but not to the text.
TEST(TypedEdits, RootOfInlineSvgKeepsItsNamespace) {
  SourceView::Options options;
  options.parseOptions.parseAsInlineSVG = true;
  SourceView view = OpenView("<svg fill='red'><rect/></svg>", options);
  EXPECT_THAT(ApplyToPane(view, {"red", "blue"}), IsAccepted());
  EXPECT_THAT(view.document().svgElement().getAttribute("xmlns"),
              Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {" fill", " xmlns='http://www.w3.org/2000/svg' fill"}),
              IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {" xmlns='http://www.w3.org/2000/svg'", ""}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
}

class RetypedTagEndTest : public testing::TestWithParam<RootStepsCase> {};

/// Each step replaces only the bytes that differ, as typing does.
TEST_P(RetypedTagEndTest, LosesNoText) {
  SourceView view = OpenView(GetParam().source);
  for (const TextEdit& step : GetParam().steps) {
    const std::size_t start = view.paneText().find(step.needle);
    ASSERT_THAT(start, testing::Ne(std::string::npos)) << step.needle;
    const std::size_t same = static_cast<std::size_t>(
        std::ranges::mismatch(step.needle, step.replacement).in1 - step.needle.begin());
    std::size_t end = step.needle.size();
    std::string replacement = step.replacement.substr(same);
    while (end > same && !replacement.empty() && step.needle[end - 1] == replacement.back()) {
      --end;
      replacement.pop_back();
    }
    ApplyAndCheck(view, {start + same, start + end, replacement});
  }
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    CutWithTheNextText, RetypedTagEndTest,
    testing::Values(
        RootStepsCase{
            "RootTagEndAndLineBreak", InSvg("\n<g id='e'/>"), {{">\n<g", "<g"}, {"<g", "><g"}}},
        RootStepsCase{"RootTagEndAndPartOfTheText",
                      InSvg("some words<g id='e'/>"),
                      {{">some words", "words"}, {"words", ">words"}}},
        RootStepsCase{"RootTagEndAndElement",
                      InSvg("<b/>\n<g id='e'/>"),
                      {{"><b/>\n<g", "<g"}, {"<g", "><g"}}},
        RootStepsCase{"RootQuoteTagEndAndLineBreak",
                      InSvg("\n<g id='e'/>"),
                      {{"\">\n<g", "<g"}, {"<g", "\"<g"}, {"\"<g", "\"><g"}}},
        RootStepsCase{"ChildTagEndAndLineBreak",
                      InSvg("<g>\n<a/></g><b/>"),
                      {{"<g>\n<a", "<g<a"}, {"<g<a", "<g><a"}}},
        RootStepsCase{"ChildTagEndAndPartOfTheText",
                      InSvg("<g>some words<a/></g><b/>"),
                      {{"<g>some ", "<g"}, {"<gwords", "<g>words"}}},
        RootStepsCase{"ChildQuoteTagEndAndLineBreak",
                      InSvg("<g id=\"e\">\n<a/></g><b/>"),
                      {{"\"e\">\n<a", "\"e<a"}, {"\"e<a", "\"e\"<a"}, {"\"e\"<a", "\"e\"><a"}}},
        RootStepsCase{"NestedTagEndAndLineBreak",
                      InSvg("<g><b>\n<a/></b><c/></g>"),
                      {{"<b>\n<a", "<b<a"}, {"<b<a", "<b><a"}}}),
    [](const testing::TestParamInfo<RootStepsCase>& info) { return info.param.name; });

TEST(TypedEdits, LineBreakBehindARemovedElementCanBeEdited) {
  SourceView view = OpenView(InSvg("\n  <g id=\"q\">\n    ab\n  </g>\n"));
  const SVGElement added = SVGElement::CreateElement(view.document(), "path").value();
  EXPECT_THAT(Find(view.document(), "#q").appendChild(added), Succeeds());
  EXPECT_THAT(ApplyToPane(view, {"ab", "abc"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#q").removeChild(added), Succeeds());
  EXPECT_THAT(ApplyToPane(view, {"</g>", "X</g>"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST(TypedEdits, TextNextToEmptiedTextCanBeEdited) {
  SourceView view = OpenView(InSvg("<g id=\"q\"><path/>ab<rect/>c</g>"));
  Find(view.document(), "rect").remove();
  XmlNode(Find(view.document(), "#q")).lastChild()->setValue("");
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g id=\"q\"><path/>ab</g>")));
  EXPECT_THAT(ApplyToPane(view, {"b</g>", "x</g>"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST(TypedEdits, AttributeOfAnElementFromTheCanvasCanBeEdited) {
  SourceView view = OpenView(InSvg("\n  <g id=\"g\">\n    <rect/>\n  </g>\n"));
  EXPECT_THAT(ApplyToPane(view, {"<rect/>", "<rect/><rect/>"}), IsAccepted());
  SVGElement added = SVGElement::CreateElement(view.document(), "rect").value();
  EXPECT_THAT(added.setAttribute("fill", "red"), Succeeds());
  EXPECT_THAT(Find(view.document(), "#g").appendChild(added), Succeeds());
  EXPECT_THAT(ApplyToPane(view, {"red", "lime"}), IsAccepted());
  EXPECT_THAT(added.getAttribute("fill"), Optional(Eq("lime")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

struct ContentCase {
  std::string name;
  std::string content;  ///< Has an element with the attribute `x='1'`.

  friend std::ostream& operator<<(std::ostream& os, const ContentCase& param) {
    return os << param.name;
  }
};

/// The parameter is the content of an element that is moved or renamed.
class UnchangedContentTest : public testing::TestWithParam<ContentCase> {
protected:
  SourceView view_ =
      OpenView(InSvg("<g id='e'>" + GetParam().content + "</g><g id='to'></g><path id='end'/>"));

  static void AppendDescendants(const SVGElement& parent, std::vector<SVGElement>& result) {
    for (auto child = parent.firstChild(); child; child = child->nextSibling()) {
      result.push_back(*child);
      AppendDescendants(*child, result);
    }
  }

  std::vector<SVGElement> descendants() {
    std::vector<SVGElement> result;
    AppendDescendants(Find(view_.document(), "#e"), result);
    return result;
  }

  /// Change the attribute `x` in the source, which must reach \p element.
  void expectSourceEditReaches(const SVGElement& element, const std::string& from,
                               const std::string& to) {
    EXPECT_THAT(ApplyToPane(view_, {"x='" + from + "'", "x='" + to + "'"}), IsAccepted());
    EXPECT_THAT(element.getAttribute("x"), Optional(Eq(to)));
    EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
  }
};

TEST_P(UnchangedContentTest, StaysTheSameWhenMovedAndMovedBack) {
  const std::vector<SVGElement> before = descendants();
  const SVGElement last = Find(view_.document(), "[x='1']");
  const SVGElement moved = Find(view_.document(), "#e");
  const std::string source(view_.sourceText());

  EXPECT_THAT(Find(view_.document(), "#to").appendChild(moved), Succeeds());
  EXPECT_THAT(descendants(), Eq(before));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
  expectSourceEditReaches(last, "1", "2");

  EXPECT_THAT(view_.document().svgElement().insertBefore(moved, Find(view_.document(), "#to")),
              Succeeds());
  EXPECT_THAT(descendants(), Eq(before));
  expectSourceEditReaches(last, "2", "1");
  EXPECT_THAT(view_.sourceText(), Eq(source));
}

TEST_P(UnchangedContentTest, StaysTheSameWhenTheParentIsRenamed) {
  const std::string source(view_.sourceText());
  const std::vector<SVGElement> before = descendants();
  const SVGElement last = Find(view_.document(), "[x='1']");
  const auto rename = [this](const std::string& from, const std::string& to) {
    // The closing tag alone does not parse, so only the second edit renames the element.
    EXPECT_THAT(ApplyToPane(view_, {"</" + from + "><g id='to'", "</" + to + "><g id='to'"}),
                IsSyntaxDraft());
    EXPECT_THAT(ApplyToPane(view_, {"<" + from + " id='e'", "<" + to + " id='e'"}), IsAccepted());
    EXPECT_THAT(view_.drafts().entries(), IsEmpty());
  };

  rename("g", "a");
  EXPECT_THAT(descendants(), Eq(before));
  expectSourceEditReaches(last, "1", "2");

  rename("a", "g");
  EXPECT_THAT(descendants(), Eq(before));
  expectSourceEditReaches(last, "2", "1");
  EXPECT_THAT(view_.sourceText(), Eq(source));
}

INSTANTIATE_TEST_SUITE_P(
    Contents, UnchangedContentTest,
    testing::Values(
        ContentCase{"OneElement", "<rect x='1'/>"}, ContentCase{"Spaces", " <rect x='1'/> "},
        ContentCase{"Lines", "\n  <circle/>\n  <rect x='1'/>\n"},
        ContentCase{"ElementAndText", "<rect x='1'/><text>a</text>"},
        ContentCase{"TextWithSpan", "<text>a<tspan>b</tspan>c</text><rect x='1'/>"},
        ContentCase{"NestedGroups", " <g> <g> <rect x='1'/> </g> </g> <g/> "},
        ContentCase{"CommentInFront", "<!--c--><rect/><rect x='1'/>"},
        ContentCase{"CommentBetween", "<rect/><!--c--><rect x='1'/>"},
        ContentCase{"CommentBehind", "<rect x='1'/><!--c-->"},
        ContentCase{"CommentInAChild", "<g><g><!--c--><rect x='1'/></g></g><rect/>"},
        ContentCase{"Instruction", "<?p d?><rect x='1'/>"},
        ContentCase{"TextAroundComment", "t<!--c--><rect x='1'/>u"},
        ContentCase{"CData", "<![CDATA[t]]><!--c--><rect x='1'/>"},
        ContentCase{"Title", "<g><title>t</title> <rect x='1'/></g>"},
        ContentCase{"Stylesheet", "<style>rect { fill: red }</style> <rect x='1'/>"},
        ContentCase{"Gradient",
                    " <linearGradient> <stop/> <stop/> </linearGradient> <rect x='1'/>"},
        ContentCase{"Use", " <circle id='c'/> <rect x='1'/> <use href='#c'/> "},
        ContentCase{"SameIdTwice", "<!--c--><rect id='i'/><rect id='i'/><rect id='j' x='1'/>"}),
    [](const testing::TestParamInfo<ContentCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
