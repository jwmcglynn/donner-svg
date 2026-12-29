/// @file
/// The types of elements that an edit adds, renames or moves into another namespace.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGWriter.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

struct TypeCase {
  std::string tag;
  ElementType type = ElementType::Unknown;
  bool experimental = false;  ///< The type exists only if experimental elements are enabled.

  friend std::ostream& operator<<(std::ostream& os, const TypeCase& param) {
    return os << param.tag;
  }
};

template <typename ElementT>
TypeCase CaseOf() {
  TypeCase result{.tag = std::string(ElementT::Tag), .type = TypeInThisBuild(ElementT::Type)};
  if constexpr (requires { ElementT::IsExperimental; }) {
    result.experimental = ElementT::IsExperimental;
  }
  return result;
}

template <typename... Types>
std::vector<TypeCase> CasesOf(entt::type_list<Types...>) {
  return {CaseOf<Types>()...};
}

using TypeParam = std::tuple<TypeCase, bool>;

/// The parameters are every element type, and whether experimental elements are enabled.
class ElementTypeTest : public testing::TestWithParam<TypeParam> {
protected:
  const std::string tag_ = std::get<0>(GetParam()).tag;
  const ElementType type_ = std::get<0>(GetParam()).experimental && !std::get<1>(GetParam())
                                ? ElementType::Unknown
                                : std::get<0>(GetParam()).type;

  static SourceView::Options options() {
    SourceView::Options result;
    result.parseOptions.enableExperimental = std::get<1>(GetParam());
    return result;
  }
};

TEST_P(ElementTypeTest, IsRightAfterInsertion) {
  SourceView view = OpenView(InSvg("<g id=\"host\"><rect/></g>"), options());
  EXPECT_THAT(ApplyToPane(view, {"<rect/>", "<" + tag_ + "/>"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#host").firstChild()->type(), Eq(type_));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options()), IsEmpty());
}

TEST_P(ElementTypeTest, IsRightAfterRename) {
  SourceView view = OpenView(InSvg("<g id=\"host\"><other/></g>"), options());
  EXPECT_THAT(ApplyToPane(view, {"other", tag_}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#host").firstChild()->type(), Eq(type_));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options()), IsEmpty());
}

TEST_P(ElementTypeTest, IsRightAfterNamespaceChange) {
  SourceView view =
      OpenView(InSvg("<g id=\"host\" xmlns:x=\"http://example.test/other\"><x:" + tag_ + "/></g>"),
               options());
  EXPECT_THAT(Find(view.document(), "#host").firstChild()->type(), Eq(ElementType::Unknown));
  EXPECT_THAT(ApplyToPane(view, {"http://example.test/other", "http://www.w3.org/2000/svg"}),
              IsAccepted());
  EXPECT_THAT(Find(view.document(), "#host").firstChild()->type(), Eq(type_));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options()), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Types, ElementTypeTest,
                         testing::Combine(testing::ValuesIn(CasesOf(AllSVGElements{})),
                                          testing::Bool()),
                         [](const testing::TestParamInfo<TypeParam>& info) {
                           return std::get<0>(info.param).tag +
                                  (std::get<1>(info.param) ? "_Experimental" : "_Default");
                         });

/// A change of the element `#e`.
struct ChangeCase {
  std::string name;
  std::string source;
  void (*change)(SourceView& view);
  ElementType before = ElementType::Unknown;
  ElementType after = ElementType::Unknown;

  friend std::ostream& operator<<(std::ostream& os, const ChangeCase& param) {
    return os << param.name;
  }
};

class TypeChangeTest : public testing::TestWithParam<ChangeCase> {};

TEST_P(TypeChangeTest, IsTheSameAsInANewDocument) {
  SourceView view = OpenView(GetParam().source);
  EXPECT_THAT(Find(view.document(), "#e").type(), Eq(GetParam().before));
  GetParam().change(view);
  EXPECT_THAT(Find(view.document(), "#e").type(), Eq(GetParam().after));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

std::string ForeignGroup() {
  return InSvg(
      "<g id=\"host\" xmlns=\"http://example.test/other\">"
      "<image id=\"e\" width=\"4\" height=\"4\" href=\"picture.png\"/></g>");
}

INSTANTIATE_TEST_SUITE_P(
    Changes, TypeChangeTest,
    testing::Values(
        ChangeCase{"UnknownToRect", InSvg("<custom id=\"e\" width=\"4\" height=\"2\"/><rect/>"),
                   [](SourceView& view) {
                     EXPECT_THAT(ApplyToPane(view, {"custom", "rect"}), IsAccepted());
                   },
                   ElementType::Unknown, ElementType::Rect},
        ChangeCase{"LetterTypedAndDeleted", InSvg("<ellipse id=\"e\" rx=\"4\" ry=\"2\"/>"),
                   [](SourceView& view) {
                     EXPECT_THAT(ApplyToPane(view, {"ellipse", "elXlipse"}), IsAccepted());
                     EXPECT_THAT(Find(view.document(), "#e").type(), Eq(ElementType::Unknown));
                     EXPECT_THAT(ApplyToPane(view, {"elXlipse", "ellipse"}), IsAccepted());
                   },
                   ElementType::Ellipse, ElementType::Ellipse},
        ChangeCase{"RectToCircle", InSvg("<rect id=\"e\" width=\"4\" r=\"3\"/>"),
                   [](SourceView& view) {
                     EXPECT_THAT(ApplyToPane(view, {"rect", "circle"}), IsAccepted());
                   },
                   ElementType::Rect, ElementType::Circle},
        ChangeCase{
            "NamespaceRemovedOnCanvas", ForeignGroup(),
            [](SourceView& view) { Find(view.document(), "#host").removeAttribute("xmlns"); },
            ElementType::Unknown, ElementType::Image},
        ChangeCase{"NamespaceEditedInSource", ForeignGroup(),
                   [](SourceView& view) {
                     EXPECT_THAT(ApplyToPane(view, {"http://example.test/other",
                                                    "http://www.w3.org/2000/svg"}),
                                 IsAccepted());
                   },
                   ElementType::Unknown, ElementType::Image},
        ChangeCase{"PrefixSetOnCanvas",
                   InSvg("<g id=\"host\" xmlns:x=\"http://example.test/other\">"
                         "<x:image id=\"e\" width=\"4\" href=\"picture.png\"/></g>"),
                   [](SourceView& view) {
                     EXPECT_THAT(Find(view.document(), "#host")
                                     .setAttribute(xml::XMLQualifiedNameRef("xmlns", "x"),
                                                   "http://www.w3.org/2000/svg"),
                                 Succeeds());
                   },
                   ElementType::Unknown, ElementType::Image},
        ChangeCase{"PrefixOfAnUntouchedChild",
                   InSvg("<g xmlns:s=\"http://www.w3.org/2000/svg\"><title/>"
                         "<s:rect id=\"e\" width=\"4\"/></g>"),
                   [](SourceView& view) {
                     EXPECT_THAT(
                         ApplyToPane(view, {"xmlns:s=\"http://www.w3.org/2000/svg\"><title/>",
                                            "xmlns:s=\"http://example.test/other\">"}),
                         IsAccepted());
                   },
                   ElementType::Rect, ElementType::Unknown}),
    [](const testing::TestParamInfo<ChangeCase>& info) { return info.param.name; });

/// Two edits after which the element `#e` has another parent. The text is a draft in between.
struct MoveCase {
  std::string name;
  std::string source;
  TextEdit first;
  TextEdit second;

  friend std::ostream& operator<<(std::ostream& os, const MoveCase& param) {
    return os << param.name;
  }
};

/// Make the edits of \p param, which must keep the element `#e`.
/// @return That element.
SVGElement MoveInSource(SourceView& view, const MoveCase& param) {
  const SVGElement before = Find(view.document(), "#e");
  EXPECT_THAT(ApplyToPane(view, param.first), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, param.second), IsAccepted());
  const SVGElement after = Find(view.document(), "#e");
  EXPECT_THAT(after, IsElement(before));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  return after;
}

class MoveToAnotherNamespaceTest : public testing::TestWithParam<MoveCase> {};

TEST_P(MoveToAnotherNamespaceTest, ChangesTheTypeOfAKeptElement) {
  SourceView view = OpenView(GetParam().source);
  EXPECT_THAT(Find(view.document(), "#e").type(), Eq(ElementType::Image));
  EXPECT_THAT(MoveInSource(view, GetParam()).type(), Eq(ElementType::Unknown));
}

INSTANTIATE_TEST_SUITE_P(
    Moves, MoveToAnotherNamespaceTest,
    testing::Values(MoveCase{"IntoTheElementInFront",
                             InSvg("<g id=\"host\" xmlns=\"http://example.test/other\"><a/></g>"
                                   "<image id=\"e\" width=\"4\"/><!--c-->"),
                             {"</g>", ""},
                             {"<!--c-->", "</g><!--c-->"}},
                    MoveCase{"IntoANewElement",
                             InSvg("<!--1--><image id=\"e\" width=\"4\"/><!--2-->"),
                             {"<!--1-->", "<!--1--><g xmlns=\"http://example.test/other\">"},
                             {"<!--2-->", "</g><!--2-->"}}),
    [](const testing::TestParamInfo<MoveCase>& info) { return info.param.name; });

/// The prefix of an attribute can mean another namespace at the new place of its element. The first
/// parameter is the namespace of the prefix at the root element, and the second that at the new
/// parent.
class MoveOfAReferenceTest : public testing::TestWithParam<std::tuple<std::string, std::string>> {};

constexpr std::string_view kXLinkUri = "http://www.w3.org/1999/xlink";

TEST_P(MoveOfAReferenceTest, UsesTheNamespaceOfTheNewPlace) {
  const auto& [rootUri, parentUri] = GetParam();
  const auto hrefWith = [](const std::string& uri) {
    return uri == kXLinkUri ? std::make_optional(RcString("#t")) : std::nullopt;
  };
  const MoveCase move{.name = "IntoANewElement",
                      .source = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:x=\"" + rootUri +
                                "\"><!--1--><a id=\"e\" x:href=\"#t\"/><!--2--></svg>",
                      .first = {"<!--1-->", "<!--1--><g xmlns:x=\"" + parentUri + "\">"},
                      .second = {"<!--2-->", "</g><!--2-->"}};
  SourceView view = OpenView(move.source);
  EXPECT_THAT(Find(view.document(), "#e").cast<SVGAElement>().href(), Eq(hrefWith(rootUri)));
  EXPECT_THAT(MoveInSource(view, move).cast<SVGAElement>().href(), Eq(hrefWith(parentUri)));
}

INSTANTIATE_TEST_SUITE_P(
    Namespaces, MoveOfAReferenceTest,
    testing::Values(std::tuple(std::string(kXLinkUri), "urn:other"),
                    std::tuple("urn:other", std::string(kXLinkUri)),
                    std::tuple(std::string(kXLinkUri), std::string(kXLinkUri))),
    ([](const testing::TestParamInfo<std::tuple<std::string, std::string>>& info) {
      return std::vector<std::string>{"BecomesInvalid", "BecomesValid", "StaysValid"}[info.index];
    }));

/// The prefix of the removed attribute has no meaning for an element without a parent.
TEST(SourceElementTypes, ReferenceRemovedOutsideOfTheDocumentIsNotUsed) {
  SourceView view =
      OpenView("<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"" + std::string(kXLinkUri) +
               "\"><defs><rect id=\"a\" width=\"4\" height=\"4\"/></defs>"
               "<use id=\"e\" xlink:href=\"#a\"/></svg>");
  SVGElement element = Find(view.document(), "#e");
  EXPECT_THAT(element.cast<SVGUseElement>().href(), Eq("#a"));
  element.remove();
  element.removeAttribute({"xlink", "href"});
  ASSERT_THAT(view.document().svgElement().appendChild(element), Succeeds());
  EXPECT_THAT(element.cast<SVGUseElement>().href(), Eq(""));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST(SourceElementTypes, ReferenceRemovedWithItsDeclarationIsNotUsed) {
  const std::string before =
      "<g xmlns:x=\"" + std::string(kXLinkUri) + "\"><a id=\"e\" x:href=\"#t\"/></g>";
  SourceView view = OpenView(InSvg(before));
  const SVGElement element = Find(view.document(), "#e");
  EXPECT_THAT(element.cast<SVGAElement>().href(), Eq(RcString("#t")));
  EXPECT_THAT(ApplyToPane(view, {before, "<switch><a id=\"e\"/></switch>"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#e"), IsElement(element));
  EXPECT_THAT(element.cast<SVGAElement>().href(), Eq(std::nullopt));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// The prefix changes its meaning while the element is not in the SVG namespace.
TEST(SourceElementTypes, ElementThatComesBackHasNoOldReference) {
  SourceView view = OpenView(InSvg("<g id=\"g\" xmlns:x=\"" + std::string(kXLinkUri) +
                                   "\"><a id=\"e\" x:href=\"#t\"/></g>"));
  SVGElement group = Find(view.document(), "#g");
  const SVGElement element = Find(view.document(), "#e");
  ASSERT_THAT(group.setAttribute("xmlns", "urn:other"), Succeeds());
  EXPECT_THAT(element.type(), Eq(ElementType::Unknown));
  ASSERT_THAT(group.setAttribute({"xmlns", "x"}, "urn:other"), Succeeds());
  group.removeAttribute("xmlns");
  EXPECT_THAT(element.type(), Eq(ElementType::A));
  EXPECT_THAT(element.cast<SVGAElement>().href(), Eq(std::nullopt));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// An animation of another namespace does nothing.
TEST(SourceElementTypes, ForeignAnimationDoesNothing) {
  SourceView view = OpenView(InSvg("<g id=\"g\"/>"));
  EXPECT_THAT(ApplyToPane(view, {"<g id=\"g\"/>",
                                 "<g xmlns:x=\"urn:other\"><x:animate id=\"e\" "
                                 "attributeName=\"width\" from=\"0\" to=\"9\" dur=\"1s\"/></g>"}),
              IsAccepted());
  EXPECT_THAT(Find(view.document(), "#e").type(), Eq(ElementType::Unknown));
  EXPECT_THAT(view.document().animationEvents(-1, 2).events, IsEmpty());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// The text of a document that was made by code declares the namespace, and so does the document.
/// A new element does not declare it again.
TEST(SourceElementTypes, NewElementUsesTheNamespaceOfAnAttachedDocument) {
  SVGDocument document;
  SVGElement group = SVGElement::CreateElement(document, "g").value();
  EXPECT_THAT(document.svgElement().appendChild(group), Succeeds());
  Expected<SourceView, DomError> view = SourceView::Attach(document);
  ASSERT_THAT(view, Succeeds());
  EXPECT_THAT(document.svgElement().getAttribute("xmlns"),
              testing::Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(DifferencesInContent(*view), IsEmpty());

  SVGElement rect = SVGElement::CreateElement(document, "rect").value();
  EXPECT_THAT(group.appendChild(rect), Succeeds());
  EXPECT_THAT(std::string(view->sourceText()), testing::HasSubstr("<g><rect/></g>"));

  EXPECT_THAT(document.svgElement().appendChild(rect), Succeeds());
  EXPECT_THAT(std::string(view->sourceText()), testing::HasSubstr("<rect/></svg>"));
  EXPECT_THAT(rect.hasAttribute("xmlns"), testing::IsFalse());
  EXPECT_THAT(DifferencesInContent(*view), IsEmpty());
}

struct RemovedDeclarationCase {
  std::string name;
  std::string source;
  xml::XMLQualifiedNameRef declaration;  ///< Declaration that the root element loses.

  friend std::ostream& operator<<(std::ostream& os, const RemovedDeclarationCase& param) {
    return os << param.name;
  }
};

class RemovedDeclarationTest : public testing::TestWithParam<RemovedDeclarationCase> {};

/// Without a view, the root element can lose the declaration of its namespace. The text of a new
/// view has it, and then the document has it too.
TEST_P(RemovedDeclarationTest, NewViewDeclaresTheNamespaceAgain) {
  std::optional<SourceView> opened = OpenView(GetParam().source);
  SVGDocument document = opened->document();
  opened.reset();
  document.svgElement().removeAttribute(GetParam().declaration);
  ASSERT_THAT(Find(document, "#g").type(), Eq(ElementType::Unknown));
  SVGElement rect = SVGElement::CreateElement(document, "rect").value();
  ASSERT_THAT(Find(document, "#m").appendChild(rect), Succeeds());

  Expected<SourceView, DomError> view = SourceView::Attach(document);

  ASSERT_THAT(view, Succeeds());
  EXPECT_THAT(document.svgElement().getAttribute(GetParam().declaration),
              testing::Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(Find(document, "#g").type(), Eq(ElementType::G));
  EXPECT_THAT(rect.getAttribute("xmlns"), testing::Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(DifferencesInContent(*view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Names, RemovedDeclarationTest,
    testing::Values(RemovedDeclarationCase{"DefaultNamespace",
                                           InSvg("<g id=\"g\"/><m xmlns=\"urn:other\" id=\"m\"/>"),
                                           "xmlns"},
                    RemovedDeclarationCase{"Prefix",
                                           "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\">"
                                           "<s:g id=\"g\"/><m id=\"m\"/></s:svg>",
                                           xml::XMLQualifiedNameRef("xmlns", "s")}),
    [](const testing::TestParamInfo<RemovedDeclarationCase>& info) { return info.param.name; });

class AttachWithDoctypeTest : public testing::TestWithParam<std::string> {};

/// The text of an attached document is a new one, without the text in front of the root element.
/// The declaration is not at its place in the file.
TEST_P(AttachWithDoctypeTest, CanBeEditedOnBothSides) {
  std::optional<SourceView> opened = OpenView(GetParam());
  SVGDocument document = opened->document();
  opened.reset();

  Expected<SourceView, DomError> view = SourceView::Attach(document);

  ASSERT_THAT(view, Succeeds());
  EXPECT_THAT(view->verifyLengthSumsForTesting(), testing::IsTrue());
  EXPECT_THAT(Find(document, "#g").setAttribute("x", "1"), Succeeds());
  EXPECT_THAT(ApplyToPane(*view, {"x=\"1\"", "x=\"2\""}, /*whileTyping=*/true), IsAccepted());
  EXPECT_THAT(Find(document, "#g").getAttribute("x"), testing::Optional(Eq("2")));
  EXPECT_THAT(std::string(view->sourceText()), Eq(WriteSvg(document).value()));
}

INSTANTIATE_TEST_SUITE_P(Sources, AttachWithDoctypeTest,
                         testing::Values("<!DOCTYPE svg>" + InSvg("<g id=\"g\"/>"),
                                         " \n<!DOCTYPE svg [<!ENTITY e \"v\">]>\n" +
                                             InSvg("<g id=\"g\"/><text>&e;</text>"),
                                         InSvg("<g id=\"g\"><!DOCTYPE x></g><a/>"),
                                         "<!DOCTYPE svg [<!ENTITY e '<g id=\"g\">v</g>'>]>" +
                                             InSvg("<a/>&e;<a/>")),
                         ([](const testing::TestParamInfo<std::string>& info) {
                           return std::vector<std::string>{"AtTheStart", "BehindWhiteSpace",
                                                           "InAnElement",
                                                           "WithTheElement"}[info.index];
                         }));

struct PrefixedInsertionCase {
  std::string name;
  Expected<void, DomError> (*insert)(SVGDocument& document, const SVGElement& element);

  friend std::ostream& operator<<(std::ostream& os, const PrefixedInsertionCase& param) {
    return os << param.name;
  }
};

using PrefixedInsertionParam = std::tuple<PrefixedInsertionCase, bool>;

/// The second parameter tells whether the document has a source view.
class PrefixedInsertionTest : public testing::TestWithParam<PrefixedInsertionParam> {};

/// Issue #3803: a new SVG element stays one in a document that has a prefix for all SVG names, and
/// the written text says so too.
TEST_P(PrefixedInsertionTest, KeepsTheTypeOfANewElement) {
  const auto& [param, withView] = GetParam();
  std::optional<SourceView> view = OpenView(
      "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\"><s:g id=\"g\"><s:path/></s:g></s:svg>");
  SVGDocument document = view->document();
  if (!withView) {
    view.reset();
  }
  const SVGElement rect = SVGElement::CreateElement(document, "rect").value();
  ASSERT_THAT(rect.type(), Eq(ElementType::Rect));

  EXPECT_THAT(param.insert(document, rect), Succeeds());

  EXPECT_THAT(rect.type(), Eq(ElementType::Rect));
  const std::string text = withView ? std::string(view->sourceText()) : WriteSvg(document).value();
  SourceView written = OpenView(text);
  EXPECT_THAT(Find(written.document(), "#g").firstChild()->type(), Eq(ElementType::Rect)) << text;
}

INSTANTIATE_TEST_SUITE_P(
    Insertions, PrefixedInsertionTest,
    testing::Combine(
        testing::Values(PrefixedInsertionCase{"InsertBefore",
                                              [](SVGDocument& document, const SVGElement& element) {
                                                SVGElement group = Find(document, "#g");
                                                return group.insertBefore(element,
                                                                          group.firstChild());
                                              }},
                        PrefixedInsertionCase{"ReplaceChild",
                                              [](SVGDocument& document, const SVGElement& element) {
                                                SVGElement group = Find(document, "#g");
                                                return group.replaceChild(
                                                    element, group.firstChild().value());
                                              }},
                        PrefixedInsertionCase{"AppendChild",
                                              [](SVGDocument& document, const SVGElement& element) {
                                                SVGElement group = Find(document, "#g");
                                                group.firstChild()->remove();
                                                return group.appendChild(element);
                                              }}),
        testing::Bool()),
    [](const testing::TestParamInfo<PrefixedInsertionParam>& info) {
      return std::get<0>(info.param).name +
             (std::get<1>(info.param) ? "_WithView" : "_WithoutView");
    });

}  // namespace
}  // namespace donner::svg::source
