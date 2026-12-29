/// @file
/// Elements that are removed and inserted again keep what they have.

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
#include "donner/base/RcString.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGImageElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/properties/PropertyRegistry.h"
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

SVGElement NewElement(SVGDocument& document, std::string_view tag) {
  return SVGElement::CreateElement(document, tag).value();
}

void SetText(SVGElement element, std::string_view text) {
  EXPECT_THAT(element.setTextContent(text), Succeeds());
}

void Append(SVGElement parent, const SVGElement& child) {
  EXPECT_THAT(parent.appendChild(child), Succeeds());
}

void AppendText(SourceView& view, std::string_view text) {
  Find(view.document(), "#e").cast<SVGTextElement>().appendText(text);
}

/// Remove `#e` and insert it at the end of `#to`.
void RemoveAndInsert(SourceView& view) {
  SVGElement element = Find(view.document(), "#e");
  element.remove();
  Append(Find(view.document(), "#to"), element);
}

struct ContentCase {
  std::string name;
  std::string content;
  void (*change)(SourceView& view);  ///< Moves the content to `#to`.
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const ContentCase& param) {
    return os << param.name;
  }
};

class KeptContentTest : public testing::TestWithParam<ContentCase> {};

TEST_P(KeptContentTest, IsWritten) {
  const auto source = [](const std::string& from, const std::string& to) {
    return InSvg("<g id=\"from\">" + from + "</g><g id=\"to\">" + to + "</g>");
  };
  SourceView view = OpenView(source(GetParam().content, ""));
  GetParam().change(view);
  EXPECT_THAT(view.sourceText(), Eq(source("", GetParam().expected)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

std::string MixedText() {
  return "<text id=\"e\">One<tspan id=\"s\">two</tspan>three<tspan>four</tspan>five</text>";
}

INSTANTIATE_TEST_SUITE_P(
    Unchanged, KeptContentTest,
    testing::Values(
        ContentCase{"MixedText", MixedText(), RemoveAndInsert, MixedText()},
        ContentCase{"Twice", MixedText(),
                    [](SourceView& view) {
                      RemoveAndInsert(view);
                      RemoveAndInsert(view);
                    },
                    MixedText()},
        ContentCase{"CDataAndReference", "<text id=\"e\">a &lt; b<![CDATA[c < d]]></text>",
                    RemoveAndInsert, "<text id=\"e\">a &lt; b<![CDATA[c < d]]></text>"},
        ContentCase{
            "TextPath", "<text id=\"e\">a<textPath href=\"#p\">b<tspan/>c</textPath>d</text>",
            RemoveAndInsert, "<text id=\"e\">a<textPath href=\"#p\">b<tspan/>c</textPath>d</text>"},
        ContentCase{"Metadata", "<metadata id=\"e\">a<x>b</x>c</metadata>", RemoveAndInsert,
                    "<metadata id=\"e\">a<x>b</x>c</metadata>"},
        ContentCase{"TitleInGroup", "<g id=\"e\"><title>a</title><desc>b</desc></g>",
                    RemoveAndInsert, "<g id=\"e\"><title>a</title><desc>b</desc></g>"},
        ContentCase{"StyleWithCData", "<style id=\"e\">a{}<![CDATA[g > a{}]]></style>",
                    RemoveAndInsert, "<style id=\"e\">a{}<![CDATA[g > a{}]]></style>"},
        ContentCase{"Spaces",
                    "<text id=\"e\" xml:space=\"preserve\"> a\n<tspan> b </tspan> c </text>",
                    RemoveAndInsert,
                    "<text id=\"e\" xml:space=\"preserve\"> a\n<tspan> b </tspan> c </text>"},
        ContentCase{"DeletedInSource", MixedText(),
                    [](SourceView& view) {
                      const SVGElement element = Find(view.document(), "#e");
                      EXPECT_THAT(ApplyToPane(view, {MixedText(), ""}), IsAccepted());
                      Append(Find(view.document(), "#to"), element);
                    },
                    MixedText()}),
    [](const testing::TestParamInfo<ContentCase>& info) { return info.param.name; });

INSTANTIATE_TEST_SUITE_P(
    Changed, KeptContentTest,
    testing::Values(
        ContentCase{"SpacesAndChild",
                    "<text id=\"e\" xml:space=\"preserve\"> a\n<tspan id=\"s\"> b </tspan></text>",
                    [](SourceView& view) {
                      SetText(Find(view.document(), "#s"), " d ");
                      AppendText(view, " e");
                      RemoveAndInsert(view);
                    },
                    "<text id=\"e\" xml:space=\"preserve\"> a\n<tspan id=\"s\"> d </tspan> e"
                    "</text>"},
        ContentCase{"WhileRemoved", "<text id=\"e\">One<tspan id=\"s\">two</tspan>three</text>",
                    [](SourceView& view) {
                      SVGElement element = Find(view.document(), "#e");
                      const SVGElement span = Find(view.document(), "#s");
                      element.remove();
                      SetText(span, "new & more");
                      element.cast<SVGTextElement>().appendText("!");
                      Append(Find(view.document(), "#to"), element);
                    },
                    "<text id=\"e\">One<tspan id=\"s\">new &amp; more</tspan>three!</text>"},
        ContentCase{"BeforeRemoval", MixedText(),
                    [](SourceView& view) {
                      SetText(Find(view.document(), "#s"), "");
                      SetText(Find(view.document(), "#e"), "new");
                      RemoveAndInsert(view);
                    },
                    "<text id=\"e\">new</text>"},
        ContentCase{"InNewParent", "<text id=\"e\">a</text>",
                    [](SourceView& view) {
                      SVGElement element = Find(view.document(), "#e");
                      element.remove();
                      Append(NewElement(view.document(), "g"), element);
                      element.cast<SVGTextElement>().appendText("!");
                      Append(Find(view.document(), "#to"), element);
                    },
                    "<text id=\"e\">a!</text>"},
        ContentCase{"AppendedTextAndNode", "<text id=\"e\">old</text>",
                    [](SourceView& view) {
                      AppendText(view, "!");
                      xml::XMLDocument tree = view.document().xmlDocument();
                      xml::XMLNode::TryCast(Find(view.document(), "#e").entityHandle())
                          ->appendChild(xml::XMLNode::CreateDataNode(tree, "tree"));
                      RemoveAndInsert(view);
                    },
                    "<text id=\"e\">old!tree</text>"},
        ContentCase{"SpanBehindText", "<text id=\"e\">a</text>",
                    [](SourceView& view) {
                      RemoveAndInsert(view);
                      const SVGElement span = NewElement(view.document(), "tspan");
                      Append(Find(view.document(), "#e"), span);
                      SetText(span, "x");
                      RemoveAndInsert(view);
                    },
                    "<text id=\"e\">a<tspan>x</tspan></text>"},
        ContentCase{"InvalidSiblingAndText", "<g id=\"e\"><rect/><text id=\"s\">old</text></g>",
                    [](SourceView& view) {
                      SetText(Find(view.document(), "#s"), "dom");
                      EXPECT_THAT(ApplyToPane(view, {"<rect/><text id=\"s\">dom",
                                                     "<rect fill=\"%\"/><text id=\"s\">new"}),
                                  IsAccepted());
                      RemoveAndInsert(view);
                    },
                    "<g id=\"e\"><rect fill=\"%\"/><text id=\"s\">new</text></g>"}),
    [](const testing::TestParamInfo<ContentCase>& info) { return info.param.name; });

INSTANTIATE_TEST_SUITE_P(
    New, KeptContentTest,
    testing::Values(ContentCase{"Elements", "",
                                [](SourceView& view) {
                                  SVGDocument& document = view.document();
                                  const SVGElement text = NewElement(document, "text");
                                  const SVGElement span = NewElement(document, "tspan");
                                  text.cast<SVGTextElement>().appendText("One");
                                  SetText(span, "two");
                                  Append(text, span);
                                  text.cast<SVGTextElement>().appendText("three");
                                  const SVGElement title = NewElement(document, "title");
                                  SetText(title, "name");
                                  const SVGElement style = NewElement(document, "style");
                                  SetText(style, "a{}");
                                  for (const SVGElement& element : {text, title, style}) {
                                    Append(Find(document, "#to"), element);
                                  }
                                },
                                "<text>One<tspan>two</tspan>three</text><title>name</title>"
                                "<style>a{}</style>"},
                    ContentCase{"TextFromNewParent", "",
                                [](SourceView& view) {
                                  const SVGElement text = NewElement(view.document(), "text");
                                  SetText(text, "a");
                                  Append(NewElement(view.document(), "g"), text);
                                  Append(Find(view.document(), "#to"), text);
                                },
                                "<text>a</text>"},
                    ContentCase{"TextWithLineBreakAndNewSpan", "",
                                [](SourceView& view) {
                                  SVGDocument& document = view.document();
                                  const SVGElement text = NewElement(document, "text");
                                  SetText(text, "a\n");
                                  Append(Find(document, "#from"), text);
                                  SVGElement span = NewElement(document, "tspan");
                                  Append(text, span);
                                  Append(Find(document, "#to"), text);
                                  EXPECT_THAT(view.sourceText(),
                                              testing::HasSubstr("<text>a\n<tspan/></text>"));
                                  EXPECT_THAT(document.querySelector("tspan"),
                                              Optional(IsElement(span)));
                                  EXPECT_THAT(span.setAttribute("fill", "red"), Succeeds());
                                },
                                "<text>a\n<tspan fill=\"red\"/></text>"},
                    ContentCase{"GroupWithTextChangedAfterwards", "",
                                [](SourceView& view) {
                                  const SVGElement group = NewElement(view.document(), "g");
                                  Append(group, NewElement(view.document(), "rect"));
                                  const SVGElement text = NewElement(view.document(), "text");
                                  SetText(text, "a");
                                  Append(group, text);
                                  Append(Find(view.document(), "#from"), group);
                                  SetText(text, "b");
                                  Append(Find(view.document(), "#to"), group);
                                },
                                "<g><rect/><text>b</text></g>"}),
    [](const testing::TestParamInfo<ContentCase>& info) { return info.param.name; });

/// The children are the same objects, and changes through the source and the canvas reach them.
class KeptChildTest : public testing::TestWithParam<bool> {};

TEST_P(KeptChildTest, CanBeChanged) {
  SourceView view = OpenView(InSvg("<text id=\"e\">a<tspan>b</tspan>c</text><g id=\"to\"/>"));
  const bool readAgain = GetParam();
  if (readAgain) {
    EXPECT_THAT(ApplyToPane(view, {"</text>", "</text><g/>"}), IsAccepted());
  }
  SVGElement span = Find(view.document(), "tspan");
  AppendText(view, "!");
  RemoveAndInsert(view);

  EXPECT_THAT(Find(view.document(), "tspan"), IsElement(span));
  EXPECT_THAT(span.setAttribute("x", "1"), Succeeds());
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("a<tspan x=\"1\">b</tspan>c!</text>"));
  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"2\""}), IsAccepted());
  EXPECT_THAT(span.getAttribute("x"), Optional(Eq("2")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(ReadAgain, KeptChildTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "EditedBefore" : "Opened";
                         });

/// Appended spaces keep an element empty for `:empty`, other text does not.
struct EmptyCase {
  std::string name;
  std::string content;
  std::string appended;
  bool empty = false;

  friend std::ostream& operator<<(std::ostream& os, const EmptyCase& param) {
    return os << param.name;
  }
};

class EmptyElementTest : public testing::TestWithParam<EmptyCase> {};

TEST_P(EmptyElementTest, IsFoundLikeInANewDocument) {
  SourceView view = OpenView(InSvg("<text id=\"e\">" + GetParam().content + "</text>"));
  AppendText(view, GetParam().appended);
  EXPECT_THAT(view.document().querySelector("text:empty").has_value(), Eq(GetParam().empty));
  SourceView fresh = OpenView(view.sourceText());
  EXPECT_THAT(fresh.document().querySelector("text:empty").has_value(), Eq(GetParam().empty));
}

INSTANTIATE_TEST_SUITE_P(Texts, EmptyElementTest,
                         testing::Values(EmptyCase{"NothingAndNothing", "", "", true},
                                         EmptyCase{"NothingAndSpace", "", " ", true},
                                         EmptyCase{"NothingAndLetter", "", "b", false},
                                         EmptyCase{"SpaceAndSpace", " ", " ", true},
                                         EmptyCase{"SpaceAndLetter", " ", "b", false},
                                         EmptyCase{"LetterAndNothing", "a", "", false},
                                         EmptyCase{"SpanAndNothing", "<tspan/>", "", false},
                                         EmptyCase{"SpaceSpanAndSpace", " <tspan/>", " ", false}),
                         [](const testing::TestParamInfo<EmptyCase>& info) {
                           return info.param.name;
                         });

TEST(RemoveAndInsert, StyleKeepsAllRules) {
  SourceView view =
      OpenView(InSvg("<style id=\"e\">rect{opacity:.2}<!--x-->"
                     "<![CDATA[rect{stroke-width:3}]]></style><rect/><g id=\"to\"/>"));
  RemoveAndInsert(view);
  const SVGElement rect = Find(view.document(), "rect");
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(.2));
  EXPECT_THAT(rect.getComputedStyle().strokeWidth.get(), Optional(Lengthd(3)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// The parameter is the size of the canvas when the stylesheet is removed.
class KeptMediaConditionTest : public testing::TestWithParam<int> {};

TEST_P(KeptMediaConditionTest, DecidesAfterwards) {
  SourceView view =
      OpenView(InSvg("<style id=\"e\" media=\"(min-width: 500px)\">rect{opacity:.2}"
                     "</style><rect/><g id=\"to\"/>"));
  view.document().setCanvasSize(GetParam(), GetParam());
  RemoveAndInsert(view);
  const SVGElement rect = Find(view.document(), "rect");
  view.document().setCanvasSize(800, 800);
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(.2));
  view.document().setCanvasSize(200, 200);
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(1.0));
}

INSTANTIATE_TEST_SUITE_P(Sizes, KeptMediaConditionTest, testing::Values(800, 200));

/// Values that were set through the element stay, with and without an ID.
class KeptValuesTest : public testing::TestWithParam<std::string> {};

TEST_P(KeptValuesTest, AreWritten) {
  SourceView view = OpenView(InSvg("<g id=\"to\"/><g id=\"e\"> <image" + GetParam() +
                                   " width=\"1\" preserveAspectRatio=\"none\"/> </g>"));
  SVGImageElement image = Find(view.document(), "image").cast<SVGImageElement>();
  image.setWidth(Lengthd(5));
  image.setHeight(Lengthd(7));
  image.setPreserveAspectRatio(PreserveAspectRatio::Default());
  RemoveAndInsert(view);
  EXPECT_THAT(Find(view.document(), "image"), IsElement(SVGElement(image)));
  EXPECT_THAT(image.width(), Optional(Lengthd(5)));
  EXPECT_THAT(image.height(), Optional(Lengthd(7)));
  EXPECT_THAT(image.preserveAspectRatio(), Eq(PreserveAspectRatio::Default()));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Ids, KeptValuesTest, testing::Values("", " id=\"i\""),
                         [](const testing::TestParamInfo<std::string>& info) {
                           return info.param.empty() ? "WithoutId" : "WithId";
                         });

/// Text with an entity of the document type stays, and deleted text does not come back.
struct EntityCase {
  std::string name;
  std::string text;
  std::optional<TextEdit> edit;
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const EntityCase& param) {
    return os << param.name;
  }
};

class KeptEntityTextTest : public testing::TestWithParam<EntityCase> {};

TEST_P(KeptEntityTextTest, IsWritten) {
  SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY n \"World\">]>" +
                             InSvg("<text id=\"e\">" + GetParam().text + "</text><g id=\"to\"/>"));
  if (GetParam().edit) {
    EXPECT_THAT(ApplyToPane(view, *GetParam().edit), IsAccepted());
  }
  RemoveAndInsert(view);
  EXPECT_THAT(Find(view.document(), "#to > #e").textContent(), Eq(GetParam().expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Texts, KeptEntityTextTest,
    testing::Values(EntityCase{"Kept", "Hello &n;", std::nullopt, "Hello World"},
                    EntityCase{"Deleted", "old", TextEdit{"old", ""}, ""},
                    EntityCase{"EntityDeleted", "Hello &n;", TextEdit{" &n;", ""}, "Hello"}),
    [](const testing::TestParamInfo<EntityCase>& info) { return info.param.name; });

/// Where the parent of a moved child is.
struct ParentCase {
  std::string name;
  /// Returns a parent with the children `rect`, `circle` and `path`.
  SVGElement (*make)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const ParentCase& param) {
    return os << param.name;
  }
};

struct MoveCase {
  std::string name;
  Expected<void, DomError> (*move)(SVGElement parent);
  std::vector<std::string> expected;

  friend std::ostream& operator<<(std::ostream& os, const MoveCase& param) {
    return os << param.name;
  }
};

std::vector<std::string> TagsOfChildren(const SVGElement& parent) {
  std::vector<std::string> result;
  for (std::optional<SVGElement> child = parent.firstChild(); child; child = child->nextSibling()) {
    result.push_back(child->tagName().toString());
  }
  return result;
}

using MoveParam = std::tuple<ParentCase, MoveCase>;

class MoveInParentTest : public testing::TestWithParam<MoveParam> {};

TEST_P(MoveInParentTest, ChangesTheOrder) {
  const auto& [parentCase, moveCase] = GetParam();
  SourceView view = OpenView(InSvg("<g id=\"p\"><rect/><circle/><path/></g><g id=\"to\"></g>"));
  const SVGElement parent = parentCase.make(view.document());

  EXPECT_THAT(moveCase.move(parent), Succeeds());
  EXPECT_THAT(TagsOfChildren(parent), Eq(moveCase.expected));

  Append(Find(view.document(), "#to"), parent);
  EXPECT_THAT(TagsOfChildren(parent), Eq(moveCase.expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Moves, MoveInParentTest,
    testing::Combine(
        testing::Values(ParentCase{"Attached",
                                   [](SVGDocument& document) { return Find(document, "#p"); }},
                        ParentCase{"Removed",
                                   [](SVGDocument& document) {
                                     SVGElement parent = Find(document, "#p");
                                     parent.remove();
                                     return parent;
                                   }},
                        ParentCase{"New",
                                   [](SVGDocument& document) {
                                     const SVGElement parent = NewElement(document, "g");
                                     for (const std::string_view tag : {"rect", "circle", "path"}) {
                                       Append(parent, NewElement(document, tag));
                                     }
                                     return parent;
                                   }}),
        testing::Values(
            MoveCase{"FirstToTheEnd",
                     [](SVGElement parent) { return parent.appendChild(*parent.firstChild()); },
                     {"circle", "path", "rect"}},
            MoveCase{"FirstInFrontOfTheLast",
                     [](SVGElement parent) {
                       return parent.insertBefore(*parent.firstChild(), parent.lastChild());
                     },
                     {"circle", "rect", "path"}},
            MoveCase{"LastInFrontOfTheFirst",
                     [](SVGElement parent) {
                       return parent.insertBefore(*parent.lastChild(), parent.firstChild());
                     },
                     {"path", "rect", "circle"}},
            MoveCase{"FirstToTheEndWithoutAReference",
                     [](SVGElement parent) {
                       return parent.insertBefore(*parent.firstChild(), std::nullopt);
                     },
                     {"circle", "path", "rect"}},
            MoveCase{"LastToTheEnd",
                     [](SVGElement parent) { return parent.appendChild(*parent.lastChild()); },
                     {"rect", "circle", "path"}})),
    [](const testing::TestParamInfo<MoveParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
    });

struct LastTextCase {
  std::string name;
  void (*change)(SourceView& view);  ///< Takes the text out of `#e`.

  friend std::ostream& operator<<(std::ostream& os, const LastTextCase& param) {
    return os << param.name;
  }
};

/// The node of an element has a copy of its text.
class LastTextTest : public testing::TestWithParam<LastTextCase> {
protected:
  static xml::XMLNode node(SourceView& view, std::string_view selector) {
    return xml::XMLNode::TryCast(Find(view.document(), selector).entityHandle()).value();
  }
};

TEST_P(LastTextTest, LeavesNoValue) {
  SourceView view = OpenView(InSvg("<text id=\"e\">words</text><text id=\"to\"/>"));
  EXPECT_THAT(node(view, "#e").value(), Optional(Eq("words")));
  GetParam().change(view);
  EXPECT_THAT(node(view, "#e").value().value_or(RcString()), Eq(""));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, LastTextTest,
    testing::Values(
        LastTextCase{"Removed",
                     [](SourceView& view) {
                       xml::XMLNode::TryCast(Find(view.document(), "#e").entityHandle())
                           ->firstChild()
                           ->remove();
                     }},
        LastTextCase{
            "Moved",
            [](SourceView& view) {
              xml::XMLNode text =
                  *xml::XMLNode::TryCast(Find(view.document(), "#e").entityHandle())->firstChild();
              xml::XMLNode::TryCast(Find(view.document(), "#to").entityHandle())->appendChild(text);
            }},
        LastTextCase{"Cleared", [](SourceView& view) { SetText(Find(view.document(), "#e"), ""); }},
        LastTextCase{
            "DeletedInSource",
            [](SourceView& view) { EXPECT_THAT(ApplyToPane(view, {"words", ""}), IsAccepted()); }}),
    [](const testing::TestParamInfo<LastTextCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
