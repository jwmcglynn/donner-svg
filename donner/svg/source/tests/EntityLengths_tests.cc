/// @file
/// Positions and edits in documents where a reference has no node, or where the value of an entity
/// looks like the end of the document type declaration.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/FileOffset.h"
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
using testing::Not;
using testing::Optional;

constexpr std::string_view kElement = "<a id=\"x\" fill=\"red\"/>";

/// A document with the entity `n`, whose content holds \ref kElement.
struct EntityCase {
  std::string name;
  std::string declarations;
  std::string content;
  /// Edits before the one of \ref kElement.
  std::vector<TextEdit> edits = {};

  friend std::ostream& operator<<(std::ostream& os, const EntityCase& param) {
    return os << param.name;
  }
};

std::string SourceOf(const EntityCase& param) {
  return "<!DOCTYPE svg [" + param.declarations + "]>" + InSvg(param.content);
}

/// The text of \p view at the position of \p node.
std::optional<std::string> TextAt(const SourceView& view, const xml::XMLNode& node) {
  const std::optional<SourceRange> range = node.getNodeLocation();
  if (!range) {
    return std::nullopt;
  }
  const std::size_t start = range->start.offset.value();
  return std::string(view.sourceText().substr(start, range->end.offset.value() - start));
}

class EntityLengthsTest : public testing::TestWithParam<EntityCase> {};

TEST_P(EntityLengthsTest, ElementHasItsPosition) {
  const SourceView view = OpenView(SourceOf(GetParam()));
  SVGDocument document = view.document();
  const SVGElement element = document.querySelector("#x").value();
  EXPECT_THAT(TextAt(view, xml::XMLNode::TryCast(element.entityHandle()).value()),
              Optional(Eq(kElement)));
}

/// The document of the view stays the same, also after an edit of the text with the reference.
TEST_P(EntityLengthsTest, EditsKeepTheElement) {
  SourceView view = OpenView(SourceOf(GetParam()));
  const SVGElement element = view.document().querySelector("#x").value();
  std::vector<TextEdit> edits = GetParam().edits;
  edits.push_back({"fill=\"red\"", "fill=\"blue\""});
  for (const TextEdit& edit : edits) {
    SCOPED_TRACE(edit.needle + " -> " + edit.replacement);
    const std::string expected = ApplyToText(std::string(view.sourceText()), edit);
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
    EXPECT_THAT(view.sourceText(), Eq(expected));
    EXPECT_THAT(view.document().querySelector("#x"), Optional(IsElement(element)));
    EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  }
  EXPECT_THAT(element.getAttribute("fill"), Optional(Eq("blue")));
}

std::string CaseName(const testing::TestParamInfo<EntityCase>& info) {
  return info.param.name;
}

INSTANTIATE_TEST_SUITE_P(
    EmptyEntity, EntityLengthsTest,
    testing::Values(
        EntityCase{"InFrontOfAnElement", "<!ENTITY n \"\">", "&n;" + std::string(kElement)},
        EntityCase{"BehindAnElement", "<!ENTITY n \"\">", std::string(kElement) + "&n;"},
        EntityCase{"TwoReferences", "<!ENTITY n \"\">", "&n;&n;" + std::string(kElement)},
        EntityCase{"InFrontOfAComment", "<!ENTITY n \"\">", "&n;<!--c-->" + std::string(kElement)},
        EntityCase{"InFrontOfText", "<!ENTITY n \"\">", "<b/>&n;text" + std::string(kElement)},
        EntityCase{"Nested", "<!ENTITY m \"\"><!ENTITY n \"&m;\">", "&n;" + std::string(kElement)},
        EntityCase{"OnlyContent",
                   "<!ENTITY n \"\">",
                   "<g>&n;</g>" + std::string(kElement),
                   {{"<g>", "<g class=\"c\">"}, {"&n;</g>", "&n;<b/></g>"}, {"&n;", ""}}},
        EntityCase{"AtTheEndOfAGroup",
                   "<!ENTITY n \"\">",
                   "<g><b/>&n;</g>&n;" + std::string(kElement),
                   {{"&n;</g>", "&n;&n;</g>"}, {"<b/>", "<b/>text"}, {"</g>&n;", "</g>"}}}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    EntityWithElementAndText, EntityLengthsTest,
    testing::Values(EntityCase{"OnlyContent",
                               "<!ENTITY n \"<b/>text\">",
                               "<g>&n;</g>" + std::string(kElement),
                               {{"</g>", "<c/></g>"}}},
                    EntityCase{"InFrontOfText",
                               "<!ENTITY n \"<b/>text\">",
                               "<g>&n;more</g>" + std::string(kElement),
                               {{"more", "words"}, {"</g>", "<c/></g>"}}},
                    EntityCase{"TextFirst",
                               "<!ENTITY n \"text<b/>\">",
                               "<g>&n;</g>" + std::string(kElement),
                               {{"</g>", "<c/></g>"}, {"&n;<c/>", "&n; more<c/>"}}},
                    EntityCase{"TextFirstAndTextBehind",
                               "<!ENTITY n \"text<b/>\">",
                               "<g>&n;\r\nmore &amp; more<c/>&n;end</g>" + std::string(kElement),
                               {{"end", "END"}, {"more<", "less<"}}},
                    EntityCase{
                        "BetweenTexts",
                        "<!ENTITY n \"in<b/>side\">",
                        "<g>one &n; two</g>" + std::string(kElement),
                        {{"one", "three"}, {"two", "four"}, {"</g>", "<c/></g>"}, {"three ", ""}}},
                    EntityCase{"BetweenTextsWithAnElementAtTheEnd",
                               "<!ENTITY n \"in<b/>\">",
                               "<g>one &n; two</g>" + std::string(kElement),
                               {{"one", "three"}, {"two", "four"}, {"</g>", "<c/></g>"}}},
                    EntityCase{"BehindAnEmptyReference", "<!ENTITY m \"\"><!ENTITY n \"<b/>text\">",
                               "<g><c/>&m;</g>&n;" + std::string(kElement)}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    EntityWithMarkup, EntityLengthsTest,
    testing::Values(EntityCase{"OpeningBracket", "<!ENTITY n \"[\">", std::string(kElement)},
                    EntityCase{"ClosingBracket", "<!ENTITY n \"]\">", std::string(kElement)},
                    EntityCase{"EndOfTheDeclaration", "<!ENTITY n \"]>\">", std::string(kElement)}),
    CaseName);

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

using Edit = Expected<void, DomError> (*)(SVGDocument& document);

/// `#g` has the text `in`, the element `#b`, the text `side` and `#d` of an entity, between the
/// texts `one ` and ` two`.
constexpr std::string_view kDeclaration =
    "<!DOCTYPE svg [<!ENTITY n \"in<b id='b'><c id='c'/></b>side<d id='d'/>\">]>";
constexpr std::string_view kReference = "<a id=\"a\"/><g id=\"g\">one &n; two<e id=\"e\"/></g>";

/// An edit on the canvas next to \ref kReference and the content of the root element behind it.
struct NextToReferenceCase {
  std::string name;
  Edit edit;
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const NextToReferenceCase& param) {
    return os << param.name;
  }
};

class EditNextToAReferenceTest : public testing::TestWithParam<NextToReferenceCase> {};

TEST_P(EditNextToAReferenceTest, KeepsTheReference) {
  SourceView view = OpenView(std::string(kDeclaration) + InSvg(kReference));
  const std::uint64_t revision = view.document().handle()->revision();
  SVGDocument document = view.document();

  EXPECT_THAT(GetParam().edit(document), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(std::string(kDeclaration) + InSvg(GetParam().expected)));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, EditNextToAReferenceTest,
    testing::Values(
        NextToReferenceCase{
            "AttributeOfAnotherElement",
            [](SVGDocument& document) { return Find(document, "#a").setAttribute("x", "1"); },
            "<a id=\"a\" x=\"1\"/><g id=\"g\">one &n; two<e id=\"e\"/></g>"},
        NextToReferenceCase{
            "AttributeOfTheParent",
            [](SVGDocument& document) { return Find(document, "#g").setAttribute("x", "1"); },
            "<a id=\"a\"/><g id=\"g\" x=\"1\">one &n; two<e id=\"e\"/></g>"},
        NextToReferenceCase{
            "AttributeBehindTheReference",
            [](SVGDocument& document) { return Find(document, "#e").setAttribute("x", "1"); },
            "<a id=\"a\"/><g id=\"g\">one &n; two<e id=\"e\" x=\"1\"/></g>"},
        NextToReferenceCase{"ElementInFront",
                            [](SVGDocument& document) {
                              const SVGElement group = Find(document, "#g");
                              return XmlNode(group).insertBefore(XmlNode(Find(document, "#a")),
                                                                 XmlNode(group).firstChild());
                            },
                            "<g id=\"g\"><a id=\"a\"/>one &n; two<e id=\"e\"/></g>"},
        NextToReferenceCase{"ElementBehind",
                            [](SVGDocument& document) {
                              return Find(document, "#g").appendChild(Find(document, "#a"));
                            },
                            "<g id=\"g\">one &n; two<e id=\"e\"/><a id=\"a\"/></g>"},
        NextToReferenceCase{
            "RemovedElement",
            [](SVGDocument& document) {
              return XmlNode(Find(document, "#g")).removeChild(XmlNode(Find(document, "#e")));
            },
            "<a id=\"a\"/><g id=\"g\">one &n; two</g>"},
        NextToReferenceCase{"MovedParent",
                            [](SVGDocument& document) {
                              return Find(document, "#a").appendChild(Find(document, "#g"));
                            },
                            "<a id=\"a\"><g id=\"g\">one &n; two<e id=\"e\"/></g></a>"},
        NextToReferenceCase{"MovedParentThenAttributeBehindTheReference",
                            [](SVGDocument& document) {
                              EXPECT_THAT(Find(document, "#a").appendChild(Find(document, "#g")),
                                          Succeeds());
                              return Find(document, "#e").setAttribute("x", "1");
                            },
                            "<a id=\"a\"><g id=\"g\">one &n; two<e id=\"e\" x=\"1\"/></g></a>"},
        NextToReferenceCase{"RemovedTextBehind",
                            [](SVGDocument& document) {
                              return XmlNode(Find(document, "#g"))
                                  .removeChild(
                                      XmlNode(Find(document, "#e")).previousSibling().value());
                            },
                            "<a id=\"a\"/><g id=\"g\">one &n;<e id=\"e\"/></g>"},
        NextToReferenceCase{"RemovedParent",
                            [](SVGDocument& document) {
                              Find(document, "#g").remove();
                              return Expected<void, DomError>();
                            },
                            "<a id=\"a\"/>"},
        NextToReferenceCase{"ChangedAndInsertedAgain",
                            [](SVGDocument& document) {
                              SVGElement group = Find(document, "#g");
                              SVGElement fromEntity = Find(document, "#b");
                              group.remove();
                              EXPECT_THAT(fromEntity.setAttribute("x", "1"), Succeeds());
                              return document.svgElement().appendChild(group);
                            },
                            "<a id=\"a\"/><g id=\"g\">one in<b id=\"b\" x=\"1\"><c id=\"c\"/></b>"
                            "side<d id=\"d\"/> two<e id=\"e\"/></g>"}),
    [](const testing::TestParamInfo<NextToReferenceCase>& info) { return info.param.name; });

/// An edit on the canvas that would change a part of the entity in \ref kReference.
struct InsideReferenceCase {
  std::string name;
  Edit edit;

  friend std::ostream& operator<<(std::ostream& os, const InsideReferenceCase& param) {
    return os << param.name;
  }
};

class EditInsideAReferenceTest : public testing::TestWithParam<InsideReferenceCase> {};

TEST_P(EditInsideAReferenceTest, IsRefused) {
  SourceView view = OpenView(std::string(kDeclaration) + InSvg(kReference));
  SVGDocument document = view.document();
  const ViewState before = StateOf(view);

  const Expected<void, DomError> result = GetParam().edit(document);

  ASSERT_THAT(result, Not(Succeeds()));
  EXPECT_THAT(result.error().message,
              Eq("The content of an entity cannot be changed through a reference"));
  EXPECT_THAT(StateOf(view), Eq(before));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, EditInsideAReferenceTest,
    testing::Values(
        InsideReferenceCase{
            "Attribute",
            [](SVGDocument& document) { return Find(document, "#b").setAttribute("x", "1"); }},
        InsideReferenceCase{
            "AttributeOfANestedElement",
            [](SVGDocument& document) { return Find(document, "#c").setAttribute("x", "1"); }},
        InsideReferenceCase{
            "RemovedElement",
            [](SVGDocument& document) {
              return XmlNode(Find(document, "#g")).removeChild(XmlNode(Find(document, "#b")));
            }},
        InsideReferenceCase{"RemovedTextInFront",
                            [](SVGDocument& document) {
                              xml::XMLNode group = XmlNode(Find(document, "#g"));
                              return group.removeChild(group.firstChild().value());
                            }},
        InsideReferenceCase{"RemovedTextBetweenItsElements",
                            [](SVGDocument& document) {
                              return XmlNode(Find(document, "#g"))
                                  .removeChild(
                                      XmlNode(Find(document, "#d")).previousSibling().value());
                            }},
        InsideReferenceCase{"ChildOfAnElement",
                            [](SVGDocument& document) {
                              return Find(document, "#b").appendChild(Find(document, "#a"));
                            }},
        InsideReferenceCase{
            "ElementBetweenItsNodes",
            [](SVGDocument& document) {
              return Find(document, "#g").insertBefore(Find(document, "#a"), Find(document, "#b"));
            }}),
    [](const testing::TestParamInfo<InsideReferenceCase>& info) { return info.param.name; });

/// The nodes from the reference are between the element and its new place.
TEST(EntityLengths, ElementMovesBehindTheReferenceNextToIt) {
  const std::string declaration = "<!DOCTYPE svg [<!ENTITY n \"<b/>\">]>";
  SourceView view = OpenView(declaration + InSvg("<a id=\"a\"/>&n;<e id=\"e\"/>"));
  SVGDocument document = view.document();
  EXPECT_THAT(document.svgElement().insertBefore(Find(document, "#a"), Find(document, "#e")),
              Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(declaration + InSvg("&n;<a id=\"a\"/><e id=\"e\"/>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// An element that is not in the tree can always be changed.
TEST(EntityLengths, DetachedElementCanBeChangedInADocumentWithMarkupInAnEntity) {
  const SourceView view = OpenView(std::string(kDeclaration) + InSvg(kReference));
  SVGDocument document = view.document();
  SVGElement element = SVGElement::CreateElement(document, "rect").value();
  EXPECT_THAT(element.setAttribute("width", "5"), Succeeds());
  EXPECT_THAT(element.getAttribute("width"), Optional(Eq("5")));
}

/// A document type declaration in the content of an element. The parser accepts it there.
struct DoctypeInContentCase {
  std::string name;
  std::string source;

  friend std::ostream& operator<<(std::ostream& os, const DoctypeInContentCase& param) {
    return os << param.name;
  }
};

class DoctypeInContentTest : public testing::TestWithParam<DoctypeInContentCase> {};

TEST_P(DoctypeInContentTest, ElementHasItsPosition) {
  const SourceView view = OpenView(GetParam().source);
  SVGDocument document = view.document();
  EXPECT_THAT(TextAt(view, XmlNode(Find(document, "#x"))), Optional(Eq(kElement)));
}

TEST_P(DoctypeInContentTest, SourceEditKeepsTheElement) {
  SourceView view = OpenView(GetParam().source);
  SVGDocument document = view.document();
  const SVGElement element = Find(document, "#x");
  const TextEdit edit{"fill=\"red\"", "fill=\"blue\""};
  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(GetParam().source, edit)));
  EXPECT_THAT(document.querySelector("#x"), Optional(IsElement(element)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

TEST_P(DoctypeInContentTest, CanvasEditsKeepTheDeclaration) {
  SourceView view = OpenView(GetParam().source);
  SVGDocument document = view.document();
  const std::uint64_t revision = document.handle()->revision();
  EXPECT_THAT(Find(document, "#x").setAttribute("fill", "blue"), Succeeds());
  std::string expected = ApplyToText(GetParam().source, {"fill=\"red\"", "fill=\"blue\""});
  EXPECT_THAT(view.sourceText(), Eq(expected));
  Find(document, "#x").remove();
  expected = ApplyToText(expected, {"<a id=\"x\" fill=\"blue\"/>", ""});
  EXPECT_THAT(view.sourceText(), Eq(expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, DoctypeInContentTest,
    testing::Values(
        DoctypeInContentCase{"InFrontOfAnElement",
                             InSvg("<!DOCTYPE x>" + std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"BehindAnElement",
                             InSvg("<b/>" + std::string(kElement) + "<!DOCTYPE x>")},
        DoctypeInContentCase{"OnlyContent",
                             InSvg("<g><!DOCTYPE x></g>" + std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"BetweenTexts", InSvg("<text>one<!DOCTYPE x>two</text>" +
                                                   std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"BehindText", InSvg("<text>one<!DOCTYPE x><b/></text>" +
                                                 std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"Two",
                             InSvg("<!DOCTYPE x>\n<!DOCTYPE y>" + std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"BehindAReference",
                             "<!DOCTYPE svg [<!ENTITY e \"\">]>" +
                                 InSvg("&e;<!DOCTYPE x>" + std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"BehindAnElementOfAnEntity",
                             "<!DOCTYPE svg [<!ENTITY n \"<c/>\">]>" +
                                 InSvg("&n;<!DOCTYPE x>" + std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"WithEntities", InSvg("<!DOCTYPE x [<!ENTITY e \"]>\">]>&e;" +
                                                   std::string(kElement) + "<b/>")},
        // The parser reads entities only in the first declaration, but the bracket in the value
        // does not end the second one either.
        DoctypeInContentCase{"SecondWithABracketInAValue",
                             "<!DOCTYPE svg>" + InSvg("<!DOCTYPE x [<!ENTITY e \"]>\">]>" +
                                                      std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"WithABracketInItsIdentifier",
                             InSvg("<!DOCTYPE x SYSTEM \"a>b\">" + std::string(kElement) + "<b/>")},
        DoctypeInContentCase{"SecondWithABracketInItsIdentifier",
                             "<!DOCTYPE svg>" + InSvg("<!DOCTYPE x SYSTEM \"a[b\">" +
                                                      std::string(kElement) + "<b/>")}),
    [](const testing::TestParamInfo<DoctypeInContentCase>& info) { return info.param.name; });

// The text behind the declaration starts at the `>` that ends it, not at the one in its identifier.
TEST(DoctypeWithABracketInItsIdentifierTest, TextBehindItIsReplacedExactly) {
  const std::string declaration = "<!DOCTYPE x SYSTEM \"a>b\">";
  SourceView view =
      OpenView("<!DOCTYPE svg>" + InSvg("<text id=\"t\">" + declaration + "hello</text>"));
  SVGDocument document = view.document();
  const std::uint64_t revision = document.handle()->revision();
  xml::XMLNode text = XmlNode(Find(document, "#t")).lastChild().value();
  ASSERT_THAT(text.value(), Optional(Eq("hello")));
  text.setValue("new");
  EXPECT_THAT(view.sourceText(),
              Eq("<!DOCTYPE svg>" + InSvg("<text id=\"t\">" + declaration + "new</text>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

TEST(DoctypeWithABracketInItsIdentifierTest, IsNotRemovedWhileItsEntitiesAreUsed) {
  SourceView view =
      OpenView(InSvg("<g id=\"g\"><!DOCTYPE x SYSTEM \"a[b\" [<!ENTITY e \"v\">]></g>"
                     "<text>&e;</text>"));
  SVGDocument document = view.document();
  const ViewState before = StateOf(view);
  EXPECT_THAT(XmlNode(document.svgElement()).removeChild(XmlNode(Find(document, "#g"))),
              Not(Succeeds()));
  EXPECT_THAT(StateOf(view), Eq(before));
}

/// An edit on the canvas in a document whose group `#g` has a document type declaration. An edit
/// of text with a reference to an entity or with the declaration is refused.
struct NextToDoctypeCase {
  std::string name;
  /// Content of the root element in front of and behind the group.
  std::string front;
  std::string behind;
  Edit edit;
  /// Content of the root element after the edit, or `std::nullopt` if the edit is refused.
  std::optional<std::string> expected;

  friend std::ostream& operator<<(std::ostream& os, const NextToDoctypeCase& param) {
    return os << param.name;
  }
};

class EditNextToADoctypeTest : public testing::TestWithParam<NextToDoctypeCase> {};

TEST_P(EditNextToADoctypeTest, HasTheMeaningOfAFreshParse) {
  const std::string source =
      InSvg(GetParam().front +
            "<g id=\"g\"><!DOCTYPE x [<!ENTITY e \"v\">]><b id=\"b\" class=\"&e;\"/></g>" +
            GetParam().behind);
  SourceView view = OpenView(source);
  const std::uint64_t revision = view.document().handle()->revision();
  SVGDocument document = view.document();
  const ViewState before = StateOf(view);
  const Expected<void, DomError> result = GetParam().edit(document);
  if (!GetParam().expected.has_value()) {
    EXPECT_THAT(result, Not(Succeeds()));
    EXPECT_THAT(StateOf(view), Eq(before));
    return;
  }
  EXPECT_THAT(result, Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg(*GetParam().expected)));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

Expected<void, DomError> RemoveGroup(SVGDocument& document) {
  return XmlNode(document.svgElement()).removeChild(XmlNode(Find(document, "#g")));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, EditNextToADoctypeTest,
    testing::Values(
        NextToDoctypeCase{"RemovedWithTheDeclaration", "<a/>", "<c/>", RemoveGroup, std::nullopt},
        NextToDoctypeCase{"RemovedInFrontOfAReference", "<a/>", "<c class=\"&e;\"/>", RemoveGroup,
                          std::nullopt},
        NextToDoctypeCase{"RemovedInFrontOfAnotherDeclaration", "<a/>", "<!DOCTYPE y><c/>",
                          RemoveGroup, std::nullopt},
        NextToDoctypeCase{"Moved", "<a/>", "<c/>",
                          [](SVGDocument& document) {
                            return document.svgElement().appendChild(Find(document, "#g"));
                          },
                          std::nullopt},
        NextToDoctypeCase{"ReferenceMovedInFront", "<a id=\"a\"/>", "",
                          [](SVGDocument& document) {
                            return Find(document, "#a").appendChild(Find(document, "#b"));
                          },
                          std::nullopt},
        NextToDoctypeCase{"MovedWithoutReferences", "<a id=\"a\"/>", "<c id=\"c\"/>",
                          [](SVGDocument& document) {
                            return Find(document, "#a").appendChild(Find(document, "#c"));
                          },
                          "<a id=\"a\"><c id=\"c\"/></a><g id=\"g\"><!DOCTYPE x [<!ENTITY e "
                          "\"v\">]><b id=\"b\" class=\"&e;\"/></g>"},
        NextToDoctypeCase{"TextOfTheDeclaration", "", "",
                          [](SVGDocument& document) -> Expected<void, DomError> {
                            xml::XMLNode text = XmlNode(Find(document, "#g")).firstChild().value();
                            text.setValue("text");
                            if (text.value() != RcString("text")) {
                              return Unexpected(DomError{DomErrorType::OperationError, "Refused"});
                            }
                            return {};
                          },
                          std::nullopt}),
    [](const testing::TestParamInfo<NextToDoctypeCase>& info) { return info.param.name; });

/// A comment in front of the root element with the same bytes as the declaration, which is in the
/// content of an element and holds only for the text behind it.
class DoctypeRepeatedInACommentTest : public testing::Test {
protected:
  static constexpr std::string_view kDeclaration = "<!DOCTYPE svg [<!ENTITY e \"x\">]>";

  static std::string source(std::string_view front, std::string_view behind) {
    return "<!--" + std::string(kDeclaration) + "-->" +
           InSvg(std::string(front) + std::string(kDeclaration) + std::string(behind));
  }
};

TEST_F(DoctypeRepeatedInACommentTest, TypedReferenceInFrontOfTheDeclaration) {
  SourceView view = OpenView(source("<text id=\"t\">a</text>", ""));
  const std::uint64_t revision = view.document().handle()->revision();
  EXPECT_THAT(ApplyToPane(view, {"a</text>", "a&e;</text>"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#t").textContent(), Eq("a&e;"));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

TEST_F(DoctypeRepeatedInACommentTest, ReferenceMovedInFrontOfTheDeclaration) {
  SourceView view = OpenView(source("<a id=\"a\"/>", "<b id=\"b\" class=\"&e;\"/>"));
  SVGDocument document = view.document();
  const ViewState before = StateOf(view);
  EXPECT_THAT(Find(document, "#a").appendChild(Find(document, "#b")), Not(Succeeds()));
  EXPECT_THAT(StateOf(view), Eq(before));
}

/// The text `side` of the entity and the text `z` are next to each other, because the declaration
/// between them has no node. Nothing tells which one the source has, so the places are not known.
TEST(EntityLengths, CanvasEditWithoutKnownPlacesIsRefused) {
  const std::string source = "<!DOCTYPE svg [<!ENTITY n \"in<c/>side\">]>" +
                             InSvg("<g>x &n;<!DOCTYPE y>z</g>" + std::string(kElement));
  SourceView view = OpenView(source);
  SVGDocument document = view.document();
  const Expected<void, DomError> result = Find(document, "#x").setAttribute("fill", "blue");
  ASSERT_THAT(result, Not(Succeeds()));
  EXPECT_THAT(result.error().message,
              Eq("The places of the nodes in the source text are not known"));
  EXPECT_THAT(view.sourceText(), Eq(source));

  const TextEdit edit{"fill=\"red\"", "fill=\"blue\""};
  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, edit)));
  EXPECT_THAT(Find(document, "#x").getAttribute("fill"), Optional(Eq("blue")));
}

/// The position of a comment between the declaration and the root element.
TEST(EntityLengths, CommentBehindADeclarationWithABracketHasItsPosition) {
  const SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY n \"[\">]><!--c-->" + InSvg(kElement));
  const xml::XMLNode root = SVGDocument(view.document()).xmlDocument().root();
  std::vector<std::string> comments;
  for (std::optional<xml::XMLNode> child = root.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Comment) {
      comments.push_back(TextAt(view, *child).value_or("no position"));
    }
  }
  EXPECT_THAT(comments, testing::ElementsAre("<!--c-->"));
}

}  // namespace
}  // namespace donner::svg::source
