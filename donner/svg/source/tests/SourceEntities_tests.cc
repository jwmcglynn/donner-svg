/// @file
/// Edits in documents with entity references and document type declarations.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Le;
using testing::Optional;

std::string CaseName(const auto& info) {
  return info.param.name;
}

constexpr std::string_view kDoctype =
    "<!DOCTYPE svg [<!ENTITY paint \"red\"><!ENTITY word \"Hi\">"
    "<!ENTITY external SYSTEM \"not-opened.svg\">]>\n";

constexpr std::string_view kContent =
    "<g id=\"g\" fill=\"&paint;\"><!--note--><rect id=\"r\" fill=\"&paint;\" width=\"1\"/>"
    "<text id=\"t\">&word; you</text></g><circle id=\"keep\" r=\"2\"/>";

std::string DoctypeSource() {
  return std::string(kDoctype) + InSvg(kContent);
}

/// The value of \p attribute on the element with the ID \p id, or its text if there is no name.
std::optional<RcString> ValueOf(SourceView& view, const std::string& id,
                                const std::string& attribute) {
  const std::optional<SVGElement> element = view.document().querySelector("#" + id);
  if (!element) {
    return std::nullopt;
  }
  return attribute.empty() ? std::make_optional(element->textContent())
                           : element->getAttribute(std::string_view(attribute));
}

struct ValueCase {
  std::string name;
  std::vector<TextEdit> edits;
  std::string id;
  std::string attribute;
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const ValueCase& param) {
    return os << param.name;
  }
};

/// Apply the edits of \p param to \p source and compare after each one.
void CheckValueCase(const std::string& source, const ValueCase& param) {
  SourceView view = OpenView(source);
  const SVGElement root = view.document().svgElement();
  std::string expected = source;
  for (const TextEdit& edit : param.edits) {
    SCOPED_TRACE(edit.needle + " -> " + edit.replacement);
    const std::uint64_t revision = view.document().handle()->revision();
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
    expected = ApplyToText(expected, edit);
    EXPECT_THAT(view.sourceText(), Eq(expected));
    EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
    EXPECT_THAT(view.document().svgElement(), IsElement(root));
  }
  EXPECT_THAT(ValueOf(view, param.id, param.attribute), Optional(Eq(param.expected)));
}

class DeclaredEntityTest : public testing::TestWithParam<ValueCase> {};

TEST_P(DeclaredEntityTest, HasTheValueOfAFreshParse) {
  CheckValueCase(DoctypeSource(), GetParam());
}

/// An edit of an element does not concern the element next to it, with or without a doctype.
TEST_P(DeclaredEntityTest, KeepsTheOtherElement) {
  SourceView view = OpenView(DoctypeSource());
  const SVGElement keep = view.document().querySelector("#keep").value();
  for (const TextEdit& edit : GetParam().edits) {
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  }
  EXPECT_THAT(view.document().querySelector("#keep"), Optional(IsElement(keep)));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, DeclaredEntityTest,
    testing::Values(
        ValueCase{"OtherAttribute", {{"width=\"1\"", "width=\"2\""}}, "r", "fill", "red"},
        ValueCase{
            "ReferenceInAttribute", {{"width=\"1\"", "stroke=\"&paint;\""}}, "r", "stroke", "red"},
        ValueCase{"ReferenceInText", {{" you", " &word;"}}, "t", "", "Hi Hi"},
        ValueCase{"ReferenceInCDataIsText", {{" you", "<![CDATA[&word;]]>"}}, "t", "", "Hi&word;"},
        ValueCase{"UnknownReferenceStays",
                  {{"width=\"1\"", "class=\"&other;\""}},
                  "r",
                  "class",
                  "&other;"},
        ValueCase{"ExternalReferenceStays",
                  {{"width=\"1\"", "class=\"&external;\""}},
                  "r",
                  "class",
                  "&external;"},
        ValueCase{"RenamedElement", {{"<rect", "<circle"}}, "r", "fill", "red"},
        ValueCase{"NewElement",
                  {{"<text", "<path id=\"n\" fill=\"&paint;\"/><text"}},
                  "n",
                  "fill",
                  "red"},
        ValueCase{"ChangedAttributeOfTheParent",
                  {{"id=\"g\"", "id=\"g\" class=\"c\""}},
                  "t",
                  "",
                  "Hi you"}),
    CaseName<testing::TestParamInfo<ValueCase>>);

/// Both tags of a group get a new name. The elements in it stay the same and keep the values of
/// their entities.
TEST(SourceEntities, RenamedGroupKeepsTheValuesInIt) {
  const TextEdit openingTag{"<g ", "<a "};
  const TextEdit closingTag{"</g>", "</a>"};
  for (const auto& [first, second] :
       {std::pair(closingTag, openingTag), std::pair(openingTag, closingTag)}) {
    SCOPED_TRACE(first.needle + " first");
    SourceView view = OpenView(DoctypeSource());
    const SVGElement rect = view.document().querySelector("#r").value();
    const SVGElement text = view.document().querySelector("#t").value();

    EXPECT_THAT(ApplyToPane(view, first), IsSyntaxDraft());
    EXPECT_THAT(ValueOf(view, "r", "fill"), Optional(Eq("red")));
    const std::uint64_t revision = view.document().handle()->revision();
    EXPECT_THAT(ApplyToPane(view, second), IsAccepted());

    EXPECT_THAT(view.sourceText(), Eq(ApplyToText(ApplyToText(DoctypeSource(), first), second)));
    EXPECT_THAT(view.document().querySelector("a > #r"), Optional(IsElement(rect)));
    EXPECT_THAT(view.document().querySelector("a > #t"), Optional(IsElement(text)));
    EXPECT_THAT(ValueOf(view, "g", "fill"), Optional(Eq("red")));
    EXPECT_THAT(ValueOf(view, "r", "fill"), Optional(Eq("red")));
    EXPECT_THAT(ValueOf(view, "t", ""), Optional(Eq("Hi you")));
    EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
  }
}

class DoctypeEditTest : public testing::TestWithParam<ValueCase> {};

TEST_P(DoctypeEditTest, HasTheValueOfAFreshParse) {
  CheckValueCase(DoctypeSource(), GetParam());
}

TEST_P(DoctypeEditTest, KeepsTheOtherElement) {
  SourceView view = OpenView(DoctypeSource());
  const SVGElement keep = view.document().querySelector("#keep").value();
  for (const TextEdit& edit : GetParam().edits) {
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  }
  EXPECT_THAT(view.document().querySelector("#keep"), Optional(IsElement(keep)));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, DoctypeEditTest,
    testing::Values(
        ValueCase{"ChangedValue", {{"\"red\"", "\"blue\""}}, "r", "fill", "blue"},
        ValueCase{"ChangedValueThenRename",
                  {{"\"red\"", "\"blue\""}, {"<rect", "<circle"}},
                  "r",
                  "fill",
                  "blue"},
        ValueCase{"RemovedEntity", {{"<!ENTITY word \"Hi\">", ""}}, "t", "", "&word; you"},
        ValueCase{"RemovedDoctype", {{std::string(kDoctype), ""}}, "r", "fill", "&paint;"}),
    CaseName<testing::TestParamInfo<ValueCase>>);

class PlainReferenceTest : public testing::TestWithParam<ValueCase> {
protected:
  static std::string source() {
    return InSvg("<rect id=\"r\" class=\"red\"/><text id=\"t\">Hello world</text>");
  }
};

TEST_P(PlainReferenceTest, HasTheValueOfAFreshParse) {
  CheckValueCase(source(), GetParam());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, PlainReferenceTest,
    testing::Values(
        ValueCase{"InAttribute", {{"red", "a&amp;b"}}, "r", "class", "a&b"},
        ValueCase{"InText", {{"world", "a&amp;b"}}, "t", "", "Hello a&b"},
        ValueCase{"NumericInText", {{"world", "&#x41;&#66;"}}, "t", "", "Hello AB"},
        ValueCase{"PlainAmpersandInText", {{"Hello world", "&"}}, "t", "", "&"},
        ValueCase{"UndeclaredInAttribute", {{"red", "&paint;"}}, "r", "class", "&paint;"},
        ValueCase{
            "TypedInParts", {{"world", "&"}, {"&", "&l"}, {"&l", "&lt;"}}, "t", "", "Hello <"},
        ValueCase{"JoinedByRemovingAnElement",
                  {{"world", "&l<tspan/>t;"}, {"<tspan/>", ""}},
                  "t",
                  "",
                  "Hello <"},
        ValueCase{"DoctypeAdded",
                  {{"red", "&paint;"}, {"<svg", "<!DOCTYPE svg [<!ENTITY paint \"blue\">]><svg"}},
                  "r",
                  "class",
                  "blue"},
        ValueCase{"DoctypeAddedInAnElement",
                  {{"<rect id=\"r\" class=\"red\"/>",
                    "<g><!DOCTYPE x [<!ENTITY example \"expanded\">]>"
                    "<text id=\"n\">&example;</text></g>"}},
                  "n",
                  "",
                  "expanded"}),
    CaseName<testing::TestParamInfo<ValueCase>>);

TEST(SourceEntities, HalfTypedDoctypeDeclaresNothing) {
  SourceView view = OpenView(InSvg("<rect id=\"r\" class=\"red\"/>"));
  const std::string source(view.sourceText());
  EXPECT_THAT(ApplyToPane(view, {"<svg", "<!DOCTYPE svg [<!ENTITY paint \"blue\"><svg"}),
              IsSyntaxDraft());
  (void)ApplyToPane(view, {"class=\"red\"", "class=\"&paint;\""});

  // Whether the second edit is accepted is open, but it must not see the declaration.
  EXPECT_THAT(ValueOf(view, "r", "class"),
              Optional(testing::AnyOf(Eq(RcString("red")), Eq(RcString("&paint;")))));
  EXPECT_THAT(view.paneText(), Eq("<!DOCTYPE svg [<!ENTITY paint \"blue\">" +
                                  ApplyToText(source, {"red", "&paint;"})));
}

/// A canvas edit cannot change a part of an entity that the file declares.
TEST(SourceEntities, CanvasEditOfTextWithADeclaredEntityIsRefused) {
  SourceView view = OpenView(DoctypeSource());
  const SVGElement text = view.document().querySelector("#t").value();
  xml::XMLNode data = xml::XMLNode::TryCast(text.entityHandle())->firstChild().value();
  const ViewState before = StateOf(view);
  data.setValue("Hi me");
  EXPECT_THAT(StateOf(view), Eq(before));
}

struct NoDoctypeCase {
  std::string name;
  std::string before;
  std::string inside;

  friend std::ostream& operator<<(std::ostream& os, const NoDoctypeCase& param) {
    return os << param.name;
  }
};

class TextLikeADoctypeTest : public testing::TestWithParam<NoDoctypeCase> {
protected:
  std::string source() const {
    return GetParam().before + InSvg("<rect id=\"r\" width=\"1\"/><text id=\"t\">" +
                                     GetParam().inside + "</text>" + std::string(2000, ' '));
  }
};

/// Such text declares nothing, so an edit reads only the changed element.
TEST_P(TextLikeADoctypeTest, KeepsElementsAndReadsLittle) {
  SourceView view = OpenView(source());
  const SVGElement text = view.document().querySelector("#t").value();
  const std::uint64_t revision = view.document().handle()->revision();
  view.resetBytesReadForTesting();
  EXPECT_THAT(ApplyToPane(view, {"width=\"1\"", "width=\"2\""}), IsAccepted());
  EXPECT_THAT(view.bytesReadForTesting(), Le(1000u));
  EXPECT_THAT(view.document().querySelector("#t"), Optional(IsElement(text)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, TextLikeADoctypeTest,
    testing::Values(NoDoctypeCase{"Comment", "<!-- <!DOCTYPE x [<!ENTITY a \"b\">]> -->", "a"},
                    NoDoctypeCase{"ProcessingInstruction", "<?tool <!DOCTYPE x [ ?>", "a"},
                    NoDoctypeCase{"CData", "", "<![CDATA[<!DOCTYPE x [<!ENTITY a \"b\">]>]]>"}),
    CaseName<testing::TestParamInfo<NoDoctypeCase>>);

struct SubsetCase {
  std::string name;
  std::string doctype;
  bool hasSubset = false;

  friend std::ostream& operator<<(std::ostream& os, const SubsetCase& param) {
    return os << param.name;
  }
};

class InternalSubsetTest : public testing::TestWithParam<SubsetCase> {};

/// Only a doctype with brackets outside of its quotes can declare entities in the document.
TEST_P(InternalSubsetTest, IsFoundInTheDoctypeOnly) {
  SourceView view = OpenView(GetParam().doctype + InSvg("<rect id=\"r\" width=\"1\"/>"));
  EXPECT_THAT(view.document().xmlDocument().declaresDoctypeInternalSubset(),
              Eq(GetParam().hasSubset));
  EXPECT_THAT(ApplyToPane(view, {"width=\"1\"", "width=\"2\""}), IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Doctypes, InternalSubsetTest,
    testing::Values(SubsetCase{"Entities", std::string(kDoctype), true},
                    SubsetCase{"Name", "<!DOCTYPE svg>", false},
                    SubsetCase{"Public",
                               "<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\" "
                               "\"http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd\">",
                               false},
                    SubsetCase{"BracketsInQuotes", "<!DOCTYPE svg SYSTEM \"schema[v2].dtd\">",
                               false}),
    CaseName<testing::TestParamInfo<SubsetCase>>);

/// The text that a new view would write has no doctype, but without a view the document keeps what
/// it knows about the one in its file.
TEST(SourceEntities, FailedAttachKeepsTheDoctype) {
  SourceView::Options options;
  options.maxAttributesPerElement = 1;
  std::optional<SourceView> opened = OpenView(std::string(kDoctype) + InSvg("<g/>"), options);
  SVGDocument document = opened->document();
  opened.reset();
  SVGElement root = document.svgElement();
  root.removeAttribute("xmlns");
  ASSERT_THAT(root.setAttribute("id", "s"), Succeeds());
  ASSERT_THAT(document.xmlDocument().declaresDoctypeInternalSubset(), testing::IsTrue());

  EXPECT_THAT(SourceView::Attach(document), testing::Not(Succeeds()));

  EXPECT_THAT(document.xmlDocument().declaresDoctypeInternalSubset(), testing::IsTrue());
}

/// Quotes and tags in a comment or instruction of the doctype have no meaning.
class CommentInDoctypeTest : public testing::TestWithParam<NoDoctypeCase> {};

TEST_P(CommentInDoctypeTest, KeepsTheDeclaredEntities) {
  const std::string source = "<!DOCTYPE svg [" + GetParam().before + "<!ENTITY paint \"red\">]>" +
                             InSvg("<rect id=\"r\" fill=\"&paint;\" width=\"1\"/>");
  CheckValueCase(source, {"Width", {{"width=\"1\"", "width=\"2\""}}, "r", "fill", "red"});
}

INSTANTIATE_TEST_SUITE_P(
    Comments, CommentInDoctypeTest,
    testing::Values(NoDoctypeCase{"Plain", "<!-- the name of the paint -->", ""},
                    NoDoctypeCase{"Apostrophe", "<!-- the paint's name -->", ""},
                    NoDoctypeCase{"Quote", "<!-- 5\" wide -->", ""},
                    NoDoctypeCase{"Tag", "<!-- <a> -->", ""},
                    NoDoctypeCase{"InstructionWithApostrophe", "<?p the paint's name ?>", ""},
                    NoDoctypeCase{"InstructionWithQuote", "<?p 5\" wide ?>", ""}),
    CaseName<testing::TestParamInfo<NoDoctypeCase>>);

struct EmptyEntityCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const EmptyEntityCase& param) {
    return os << param.name;
  }
};

/// A reference to an entity without text has bytes in the source, but no node.
class EmptyEntityTest : public testing::TestWithParam<EmptyEntityCase> {};

TEST_P(EmptyEntityTest, KeepsTheReferenceInTheSource) {
  const std::string source =
      "<!DOCTYPE svg [<!ENTITY n \"\">]>" + InSvg("<g id=\"g\" fill=\"red\">&n;</g>");
  SourceView view = OpenView(source);
  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, GetParam().edit)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Edits, EmptyEntityTest,
                         testing::Values(EmptyEntityCase{"AttributeOfTheParent", {"red", "blue"}},
                                         EmptyEntityCase{"ReferenceRemoved", {"&n;", ""}},
                                         EmptyEntityCase{"ReferenceReplacedByAnElement",
                                                         {"&n;", "<b/>"}},
                                         EmptyEntityCase{"TextBehindTheReference", {"n;", "n;x"}}),
                         CaseName<testing::TestParamInfo<EmptyEntityCase>>);

/// The same in the root element.
class EmptyEntityInRootTest : public testing::TestWithParam<EmptyEntityCase> {};

TEST_P(EmptyEntityInRootTest, KeepsTheReferenceInTheSource) {
  const std::string source =
      "<!DOCTYPE svg [<!ENTITY n \"\">]><svg fill=\"red\" "
      "xmlns=\"http://www.w3.org/2000/svg\">&n;</svg>";
  SourceView view = OpenView(source);
  const SVGElement root = view.document().svgElement();
  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, GetParam().edit)));
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Edits, EmptyEntityInRootTest,
                         testing::Values(EmptyEntityCase{"Attribute", {"red", "blue"}},
                                         EmptyEntityCase{"RemovedWithTheTagEnd", {"\">&n;", "\">"}},
                                         EmptyEntityCase{"ReplacedWithTheTagEnd",
                                                         {"\">&n;", "\"><b/>"}}),
                         CaseName<testing::TestParamInfo<EmptyEntityCase>>);

/// A way to change the declaration of the entity `paint`, whose value is "red".
struct DeclarationChange {
  std::string name;
  void (*apply)(SourceView& view);

  friend std::ostream& operator<<(std::ostream& os, const DeclarationChange& param) {
    return os << param.name;
  }
};

class RemovedReferenceTest : public testing::TestWithParam<DeclarationChange> {};

/// An element keeps the value of its attribute while it is not in the document. The reference that
/// it had in the source stands for another value, or for none, when it comes back. So the element
/// is written from its values, in the order that the tree has for the attributes.
TEST_P(RemovedReferenceTest, ElementComesBackWithItsValue) {
  SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY paint \"red\">]>" +
                             InSvg("<rect id=\"r\" fill=\"&paint;\"/>"));
  SVGElement root = view.document().svgElement();
  SVGElement rect = view.document().querySelector("#r").value();
  rect.remove();
  GetParam().apply(view);
  EXPECT_THAT(root.appendChild(rect), Succeeds());
  EXPECT_THAT(std::string(view.sourceText()), testing::HasSubstr("<rect fill=\"red\" id=\"r\"/>"));
  EXPECT_THAT(ValueOf(view, "r", "fill"), Optional(Eq("red")));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

void RemoveDoctypeNode(SourceView& view) {
  const xml::XMLNode root = view.document().xmlDocument().root();
  for (std::optional<xml::XMLNode> child = root.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::DocType) {
      child->remove();
      return;
    }
  }
  ADD_FAILURE() << "The document has no DOCTYPE";
}

INSTANTIATE_TEST_SUITE_P(
    Changes, RemovedReferenceTest,
    testing::Values(DeclarationChange{"OtherValue",
                                      [](SourceView& view) {
                                        EXPECT_THAT(ApplyToPane(view, {"\"red\"", "\"blue\""}),
                                                    IsAccepted());
                                      }},
                    DeclarationChange{
                        "RemovedInTheText",
                        [](SourceView& view) {
                          EXPECT_THAT(
                              ApplyToPane(view, {"<!DOCTYPE svg [<!ENTITY paint \"red\">]>", ""}),
                              IsAccepted());
                        }},
                    DeclarationChange{"RemovedInTheTree", &RemoveDoctypeNode}),
    CaseName<testing::TestParamInfo<DeclarationChange>>);

/// A document with \p count references to a declared entity.
std::string SourceWithReferences(std::size_t count) {
  std::string content = "<rect id=\"r\" class=\"a\"/><g>";
  for (std::size_t i = 0; i < count; ++i) {
    content += "<e k=\"&paint;\"/>";
  }
  return std::string(kDoctype) + InSvg(content + "</g>");
}

/// The parser replaces at most this many references in a document.
constexpr std::size_t kMaximumSubstitutions = 1000;

TEST(SourceEntityBudget, CountsTheWholeDocumentAtTheLimit) {
  SourceView view = OpenView(SourceWithReferences(kMaximumSubstitutions - 1));
  EXPECT_THAT(ApplyToPane(view, {"class=\"a\"", "class=\"&paint;\""}), IsAccepted());
  EXPECT_THAT(ValueOf(view, "r", "class"), Optional(Eq("red")));
}

TEST(SourceEntityBudget, RefusesOneMoreThanTheLimit) {
  ASSERT_THAT(OpenError(SourceWithReferences(kMaximumSubstitutions)), Eq(std::nullopt));
  SourceView view = OpenView(SourceWithReferences(kMaximumSubstitutions));
  const std::string source(view.sourceText());
  EXPECT_THAT(ApplyToPane(view, {"class=\"a\"", "class=\"&paint;\""}), IsLimitDraft());
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(ValueOf(view, "r", "class"), Optional(Eq("a")));
}

}  // namespace
}  // namespace donner::svg::source
