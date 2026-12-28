/// @file
/// Edits of unusual sources that can be opened: long or quoted namespace values, entities that
/// contain elements, element names that the source view also uses itself, deep nesting, long
/// values, and many references to entities. The accepted text and the document must agree after
/// every edit.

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
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/RcString.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Le;
using testing::Ne;
using testing::Not;
using testing::Optional;

std::string CaseName(const auto& info) {
  return info.param.name;
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

std::string Repeat(std::string_view text, int count) {
  std::string result;
  for (int i = 0; i < count; ++i) {
    result += text;
  }
  return result;
}

/// An edit of the source pane that keeps the text around it.
struct TypedText {
  std::string behind;   ///< The edit starts behind the first occurrence of this text.
  std::string removed;  ///< Text that is removed there.
  std::string typed;    ///< Text that takes its place.
};

SourceEditResult Type(SourceView& view, const TypedText& edit) {
  const std::size_t found = view.paneText().find(edit.behind + edit.removed);
  if (found == std::string::npos) {
    ADD_FAILURE() << "\"" << edit.behind << edit.removed << "\" is not in " << view.paneText();
    return SourceEditResult{.refused = true};
  }
  const std::size_t start = found + edit.behind.size();
  return view.applyEdit(SourceEdit{
      .start = start,
      .end = start + edit.removed.size(),
      .replacement = edit.typed,
  });
}

/// Everything that differs between the document and a new view of the accepted text. Drafts are
/// allowed, and so is an edit that was not accepted and left the revision as it was.
std::vector<std::string> DifferencesInAcceptedText(SourceView& view,
                                                   const SourceView::Options& options = {}) {
  std::vector<std::string> differences = DifferencesFromFreshParse(view, 0, options);
  std::erase_if(differences, [](const std::string& line) {
    return line.starts_with("[Revision]") || line.starts_with("open draft: ");
  });
  return differences;
}

/// Like \ref DifferencesInAcceptedText, without the positions. A node from an entity has no place
/// of its own in the text.
std::vector<std::string> DifferencesWithoutPositions(SourceView& view,
                                                     const SourceView::Options& options = {}) {
  std::vector<std::string> differences = DifferencesInAcceptedText(view, options);
  std::erase_if(differences, [](const std::string& line) {
    return line.starts_with("position: ") || line == "the lengths do not add up";
  });
  return differences;
}

struct NamespaceValueCase {
  std::string name;
  std::string declaration;

  friend std::ostream& operator<<(std::ostream& os, const NamespaceValueCase& param) {
    return os << param.name;
  }
};

class NamespaceValueTest : public testing::TestWithParam<NamespaceValueCase> {};

/// The value of a namespace does not matter for edits below its declaration.
TEST_P(NamespaceValueTest, DoesNotChangeEditsBelowIt) {
  SourceView view = OpenView("<svg xmlns=\"http://www.w3.org/2000/svg\" " + GetParam().declaration +
                             "><g id=\"g\"><rect id=\"r\"/>hello</g><circle id=\"c\"/></svg>");

  EXPECT_THAT(Type(view, {"/>h", "", "X"}), IsAccepted());
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
  EXPECT_THAT(view.document().querySelector("#r"), Ne(std::nullopt));

  Find(view.document(), "#c").remove();
  EXPECT_THAT(view.sourceText(),
              Eq("<svg xmlns=\"http://www.w3.org/2000/svg\" " + GetParam().declaration +
                 "><g id=\"g\"><rect id=\"r\"/>hXello</g></svg>"));
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Values, NamespaceValueTest,
    testing::Values(
        NamespaceValueCase{"Plain", "xmlns:a=\"http://example.com/a\""},
        NamespaceValueCase{"References", "xmlns:a=\"http://example.com/?a=1&amp;b=2&lt;\""},
        NamespaceValueCase{"DoubleQuotes", "xmlns:a='a \"b\" c'"},
        NamespaceValueCase{"SingleQuotes", "xmlns:a=\"a 'b' c\""},
        NamespaceValueCase{"Tab", "xmlns:a=\"a&#9;b\""},
        NamespaceValueCase{"EndOfATag", "xmlns:a='\"/><path z=\"'"},
        NamespaceValueCase{"TagOfTheSourceView", "xmlns:a='\"/><__donner_run__ z=\"'"},
        NamespaceValueCase{"Elements",
                           "xmlns:a='\"><path id=\"p\"/><path id=\"q\"/></__donner_run__>"
                           "<__donner_run__ z=\"'"}),
    [](const auto& info) { return CaseName(info); });

using ChangeResult = Expected<void, DomError>;

/// A change on the canvas next to, around or in the content of an entity.
struct EntityContentCase {
  std::string name;
  std::string entity;
  std::string content;
  ChangeResult (*change)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const EntityContentCase& param) {
    return os << param.name;
  }
};

ChangeResult RemoveFromParent(SVGDocument& document, std::string_view selector) {
  const SVGElement element = Find(document, selector);
  return element.parentElement().value().removeChild(element);
}

class EntityContentTest : public testing::TestWithParam<EntityContentCase> {};

/// The change is either written or refused. The text never says something else than the document.
TEST_P(EntityContentTest, AgreesWithTheText) {
  const EntityContentCase& param = GetParam();
  SourceView view =
      OpenView("<!DOCTYPE svg [<!ENTITY e '" + param.entity + "'>]>" + InSvg(param.content));
  const std::string before(view.sourceText());

  if (!param.change(view.document()).has_value()) {
    EXPECT_THAT(view.sourceText(), Eq(before));
  }
  EXPECT_THAT(DifferencesWithoutPositions(view), IsEmpty());
}

std::vector<EntityContentCase> EntityContentCases() {
  const std::string two = "<path id=\"p\"/><path id=\"q\"/>";
  const std::string behindTwo = "&e;<rect id=\"r\"/><circle id=\"c\"/>";
  const std::string open = "<g id=\"o\">";
  const std::string inOpen = "&e;<rect id=\"r\"/></g><circle id=\"c\"/><path id=\"p\"/>";
  const auto setOnRect = [](SVGDocument& document) -> ChangeResult {
    return Find(document, "#r").setAttribute("fill", "red");
  };
  const auto setOnRoot = [](SVGDocument& document) -> ChangeResult {
    return document.svgElement().setAttribute("fill", "red");
  };
  const auto setOnPath = [](SVGDocument& document) -> ChangeResult {
    return Find(document, "#p").setAttribute("fill", "red");
  };
  const auto removePath = [](SVGDocument& document) -> ChangeResult {
    return RemoveFromParent(document, "#p");
  };
  const auto removeCircle = [](SVGDocument& document) -> ChangeResult {
    return RemoveFromParent(document, "#c");
  };
  const auto append = [](SVGDocument& document) -> ChangeResult {
    return document.svgElement().appendChild(SVGElement::CreateElement(document, "line").value());
  };
  return {
      {"TwoElements_SetBehind", two, behindTwo, setOnRect},
      {"TwoElements_SetOnParent", two, behindTwo, setOnRoot},
      {"TwoElements_SetInside", two, behindTwo, setOnPath},
      {"TwoElements_RemoveInside", two, behindTwo, removePath},
      {"TwoElements_RemoveBehind", two, behindTwo, removeCircle},
      {"TwoElements_Append", two, behindTwo, append},
      {"OpeningTag_SetInside", open, inOpen, setOnRect},
      {"OpeningTag_SetOnParent", open, inOpen, setOnRoot},
      {"OpeningTag_RemoveBehind", open, inOpen, removeCircle},
      {"OpeningTag_RemoveLast", open, inOpen, removePath},
      {"OpeningTag_Append", open, inOpen, append},
  };
}

INSTANTIATE_TEST_SUITE_P(Changes, EntityContentTest, testing::ValuesIn(EntityContentCases()),
                         [](const auto& info) { return CaseName(info); });

/// Typed text with element names that the source view also uses itself.
struct ReservedNameCase {
  std::string name;
  std::string content;
  std::vector<TypedText> edits;

  friend std::ostream& operator<<(std::ostream& os, const ReservedNameCase& param) {
    return os << param.name;
  }
};

class ReservedNameTest : public testing::TestWithParam<ReservedNameCase> {};

/// Such text may stay a draft, but it is not taken for something else.
TEST_P(ReservedNameTest, IsNotSpecial) {
  SourceView view = OpenView(InSvg(GetParam().content));
  for (const TypedText& edit : GetParam().edits) {
    SCOPED_TRACE("typed " + edit.typed);
    (void)Type(view, edit);
    EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
  }
  EXPECT_THAT(view.document().svgElement().setAttribute("fill", "red"), Succeeds());
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
}

std::vector<ReservedNameCase> ReservedNameCases() {
  const std::string large = "<g id=\"large\">" + std::string(1000, 'x') + "</g>";
  const std::string keep = "<__donner_keep__ k=\"0\"/>";
  return {
      {"TagsThatClose",
       "<g id=\"g\">X</g>",
       {{"\"g\">", "X", "</__donner_run__><__donner_run__><rect/><rect/>"}}},
      {"BehindTheOpeningTag", large + "<rect id=\"r\"/>", {{"svg\">", "", keep}}},
      {"InNewElement",
       "<g>T" + large + "</g>",
       {{"<g>", "T", "<a>" + keep + "<path id=\"b\"/></a>"}}},
      {"OtherNumber", "<g>T" + large + "</g>", {{"<g>", "T", "<__donner_keep__ k=\"1\"/>"}}},
      {"InFrontOfKeptElement",
       "<g>T" + large + "U</g><path id=\"p\"/>",
       {{"<g>", "T", "<a id=\"n\">" + keep}, {"x</g>", "U", "<b/></a><path id=\"q\"/>"}}},
      {"AlreadyInTheFile",
       "<g><a>" + keep + "<path id=\"b\"/></a>HELLO" + large + "</g>",
       {{"HEL", "", "Q"}}},
      {"CharacterDataAroundKeptElement",
       "<g>A<rect id=\"r\"/>B</g>",
       {{"<g>", "", "<![CDATA["}, {"/>B", "", "]]>"}}},
  };
}

INSTANTIATE_TEST_SUITE_P(Edits, ReservedNameTest, testing::ValuesIn(ReservedNameCases()),
                         [](const auto& info) { return CaseName(info); });

class NestedDraftTest : public testing::TestWithParam<int> {};

/// An element without a closing tag may be read together with each of its ancestors, but the
/// source is not read again for every one of them.
TEST_P(NestedDraftTest, ReadsTheSourceOnlyAFewTimes) {
  const int depth = GetParam();
  SourceView view = OpenView(
      InSvg(Repeat("<g>", depth) + Repeat("<a b=\"1\"/>", 2000) + "END" + Repeat("</g>", depth)));
  const std::uint64_t few = 8 * view.sourceText().size();

  view.resetBytesReadForTesting();
  EXPECT_THAT(Type(view, {"END", "", "<b>"}), IsSyntaxDraft());
  EXPECT_THAT(view.bytesReadForTesting(), Le(few)) << "first edit";

  view.resetBytesReadForTesting();
  EXPECT_THAT(Type(view, {"END<b>", "", "x"}), IsSyntaxDraft());
  EXPECT_THAT(view.bytesReadForTesting(), Le(few)) << "second edit";

  view.resetBytesReadForTesting();
  EXPECT_THAT(view.document().svgElement().setAttribute("fill", "red"), Succeeds());
  EXPECT_THAT(view.bytesReadForTesting(), Le(few)) << "change on the canvas";
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Depths, NestedDraftTest, testing::Values(5, 50, 200),
                         testing::PrintToStringParamName());

/// Options and a document in which ten references to an entity are allowed.
SourceView::Options TenReferences() {
  SourceView::Options options;
  options.maxEntitySubstitutions = 10;
  return options;
}

constexpr std::string_view kShortEntity = "<!DOCTYPE svg [<!ENTITY e 'xy'>]>";

class ReferenceLimitTest : public testing::TestWithParam<bool> {};

/// Eight references fit, eight more in another group do not, with or without an earlier draft.
TEST_P(ReferenceLimitTest, CountsAllGroups) {
  std::string content = "<g id=\"d\">D</g>";
  for (int i = 0; i < 6; ++i) {
    content += "<g>T" + std::to_string(i) + std::string(600, 'z') + "</g>";
  }
  SourceView view = OpenView(std::string(kShortEntity) + InSvg(content), TenReferences());
  if (GetParam()) {
    EXPECT_THAT(Type(view, {"\"d\">", "", "</x>"}), IsSyntaxDraft());
  }

  for (int i = 0; i < 6; ++i) {
    SCOPED_TRACE(testing::Message() << "group " << i);
    const SourceEditResult result = Type(view, {"<g>", "T" + std::to_string(i), Repeat("&e;", 8)});
    EXPECT_THAT(result, i == 0 ? testing::Matcher<const SourceEditResult&>(IsAccepted())
                               : testing::Matcher<const SourceEditResult&>(Not(IsAccepted())));
    EXPECT_THAT(OpenError(view.sourceText(), TenReferences()), Eq(std::nullopt));
  }
  EXPECT_THAT(DifferencesInAcceptedText(view, TenReferences()), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Drafts, ReferenceLimitTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "WithDraft" : "WithoutDraft";
                         });

/// References in a removed element count again when it is inserted again.
TEST(ReferenceLimit, CountsAnElementThatIsInsertedAgain) {
  SourceView view = OpenView(
      std::string(kShortEntity) + InSvg("<text id=\"t\">" + Repeat("&e;", 8) + "</text><g>T</g>"),
      TenReferences());
  const SVGElement text = Find(view.document(), "#t");
  EXPECT_THAT(RemoveFromParent(view.document(), "#t"), Succeeds());
  EXPECT_THAT(Type(view, {"<g>", "T", Repeat("&e;", 8)}), IsAccepted());
  const std::string before(view.sourceText());

  if (!view.document().svgElement().appendChild(text).has_value()) {
    EXPECT_THAT(view.sourceText(), Eq(before));
  }
  EXPECT_THAT(OpenError(view.sourceText(), TenReferences()), Eq(std::nullopt));
  EXPECT_THAT(DifferencesInAcceptedText(view, TenReferences()), IsEmpty());
}

/// An edit that skips the drafts has the same size limit as a typed one.
TEST(AcceptedDocumentEdit, IsNotLargerThanTheLimit) {
  SourceView::Options options;
  options.maximumSourceSize = 200;
  SourceView view = OpenView(InSvg("<g>hello</g>"), options);
  const std::string before(view.sourceText());
  const std::size_t start = before.find("hello");

  EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start, std::string(5000, 'x')),
              Not(IsAccepted()));
  EXPECT_THAT(view.sourceText(), Eq(before));
  EXPECT_THAT(DifferencesInAcceptedText(view, options), IsEmpty());
}

/// A removed element that changed elsewhere is written as it is now, not as it was.
TEST(MovedElement, IsWrittenWithItsLastContent) {
  SourceView view =
      OpenView(InSvg("<g id=\"g\"><g id=\"c\"><rect id=\"k\"/></g></g><g id=\"h\"/>"));
  SVGDocument& document = view.document();
  SVGElement moved = Find(document, "#c");
  moved.remove();
  EXPECT_THAT(Find(document, "#h").appendChild(moved), Succeeds());
  Find(document, "#k").remove();
  EXPECT_THAT(moved.setAttribute("fill", "red"), Succeeds());
  Find(document, "#h").remove();
  EXPECT_THAT(document.svgElement().appendChild(moved), Succeeds());

  EXPECT_THAT(document.querySelector("#k"), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#c")->getAttribute("fill"), Optional(Eq("red")));
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
}

struct SecondRootCase {
  std::string name;
  bool behind = false;

  friend std::ostream& operator<<(std::ostream& os, const SecondRootCase& param) {
    return os << param.name;
  }
};

class SecondRootTest : public testing::TestWithParam<SecondRootCase> {};

/// A document has one root element.
TEST_P(SecondRootTest, IsNotAccepted) {
  SourceView view = OpenView(InSvg("<rect/>"));
  const std::string before(view.sourceText());
  const std::size_t place = GetParam().behind ? before.size() : 0;

  EXPECT_THAT(view.applyEdit(SourceEdit{.start = place, .end = place, .replacement = "<g/>"}),
              Not(IsAccepted()));
  EXPECT_THAT(view.sourceText(), Eq(before));
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Places, SecondRootTest,
                         testing::Values(SecondRootCase{"InFront", false},
                                         SecondRootCase{"Behind", true}),
                         [](const auto& info) { return CaseName(info); });

/// Typing inside the name of a reference selects another entity.
struct ReferenceNameCase {
  std::string name;
  std::string longerValue;  ///< Value of the entity `ab`. The entity `a` is `x`.
  std::string content;
  TypedText edit;
  bool opens = true;  ///< Whether a new view opens the text after the edit.

  friend std::ostream& operator<<(std::ostream& os, const ReferenceNameCase& param) {
    return os << param.name;
  }
};

class ReferenceNameTest : public testing::TestWithParam<ReferenceNameCase> {};

/// The edit has the result that opening the new text has.
TEST_P(ReferenceNameTest, HasTheResultOfANewView) {
  const ReferenceNameCase& param = GetParam();
  SourceView::Options options;
  options.maxEntitySubstitutions = 6;
  const std::string source = "<!DOCTYPE svg [<!ENTITY a 'x'><!ENTITY ab '" + param.longerValue +
                             "'>]>" + InSvg("<g>&a;&a;&a;&a;</g>" + param.content);
  const std::string edited = ApplyToText(
      source, {param.edit.behind + param.edit.removed, param.edit.behind + param.edit.typed});
  if (param.opens) {
    ASSERT_THAT(OpenError(edited, options), Eq(std::nullopt));
  } else {
    ASSERT_THAT(OpenError(edited, options), Ne(std::nullopt));
  }
  SourceView view = OpenView(source, options);

  const SourceEditResult result = Type(view, param.edit);

  EXPECT_THAT(view.paneText(), Eq(edited));
  if (param.opens) {
    EXPECT_THAT(result, IsAccepted());
    EXPECT_THAT(view.sourceText(), Eq(edited));
  } else {
    EXPECT_THAT(result, Not(IsAccepted()));
    EXPECT_THAT(view.sourceText(), Eq(source));
  }
  EXPECT_THAT(DifferencesWithoutPositions(view, options), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Names, ReferenceNameTest,
    testing::Values(
        ReferenceNameCase{"OtherText", "y", "<text id=\"t\">&a;</text>", {"\"t\">&a", "", "b"}},
        ReferenceNameCase{
            "OtherAttributeValue", "y", "<rect class=\"&a;\"/>", {"class=\"&a", "", "b"}},
        ReferenceNameCase{
            "LetterDeleted", "y", "<text id=\"t\">&ab;</text>", {"\"t\">&a", "b", ""}},
        ReferenceNameCase{"UnknownName", "y", "<text id=\"t\">&a;</text>", {"\"t\">&a", "", "c"}},
        ReferenceNameCase{
            "Element", "<path id=\"p\"/>", "<g id=\"t\">&a;</g>", {"\"t\">&a", "", "b"}},
        ReferenceNameCase{"SeveralReferences",
                          "&a;&a;&a;&a;&a;",
                          "<text id=\"t\">&a;</text>",
                          {"\"t\">&a", "", "b"},
                          /*opens=*/false},
        ReferenceNameCase{"SeveralReferencesInAttribute",
                          "&a;&a;&a;&a;&a;",
                          "<rect class=\"&a;\"/>",
                          {"class=\"&a", "", "b"},
                          /*opens=*/false}),
    [](const auto& info) { return CaseName(info); });

/// The parameter is the length of the path data in front of the pasted tags.
class PasteBehindALongPathTest : public testing::TestWithParam<int> {};

/// The two tags are valid only together with the group around them. The text in front of them does
/// not matter for that, however long it is.
TEST_P(PasteBehindALongPathTest, SplitsTheGroup) {
  const std::string path =
      "<path id=\"p\" d=\"M0 0" + Repeat("L1 1", (GetParam() - 4) / 4) + "\"/>";
  SourceView view = OpenView(InSvg("<g>" + path + "</g>"));

  EXPECT_THAT(Type(view, {"\"/>", "", "</g><g>"}), IsAccepted());

  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  // The texts are too long to print them.
  const std::string expected = InSvg("<g>" + path + "</g><g></g>");
  const auto difference = std::ranges::mismatch(view.sourceText(), expected);
  EXPECT_THAT(difference.in1 - view.sourceText().begin(), Eq(std::ssize(expected)));
  EXPECT_THAT(view.sourceText().size(), Eq(expected.size()));
  EXPECT_THAT(DifferencesInAcceptedText(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Lengths, PasteBehindALongPathTest,
                         testing::Values(1'000, 200'000, 300'000),
                         testing::PrintToStringParamName());

TEST(SourceEncodingTest, Utf16FileKeepsItsDeclarationWhileItIsEdited) {
  const std::string source =
      "<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n" + InSvg("<rect id=\"r\" fill=\"red\"/>");
  std::string bytes = "\xFF\xFE";
  for (const char ch : source) {
    bytes.push_back(ch);
    bytes.push_back('\0');
  }
  SourceView view = OpenView(bytes);
  EXPECT_THAT(view.sourceEncoding(), Eq(xml::XMLSourceEncoding::Utf16LeBom));
  EXPECT_THAT(view.sourceText(), Eq(source));

  EXPECT_THAT(Type(view, {"fill=\"", "red", "blue"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#r").getAttribute("fill"), Optional(RcString("blue")));

  EXPECT_THAT(Type(view, {"encoding=\"", "UTF-16", "UTF-8"}), Not(IsAccepted()));
  EXPECT_FALSE(Type(view, {"encoding=\"", "UTF-8", "UTF-16"}).refused);
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.sourceEncoding(), Eq(xml::XMLSourceEncoding::Utf16LeBom));
}

TEST(SourceEncodingTest, Utf8FileIsUtf8) {
  EXPECT_THAT(OpenView(InSvg("<rect/>")).sourceEncoding(), Eq(xml::XMLSourceEncoding::Utf8));
}

}  // namespace
}  // namespace donner::svg::source
