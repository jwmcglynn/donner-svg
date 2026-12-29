/// @file
/// The steps of reported issues that no other test runs as they were reported.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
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
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

SVGElement NewElement(SVGDocument& document, std::string_view tag) {
  return SVGElement::CreateElement(document, tag).value();
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

template <typename Param>
std::string CaseName(const testing::TestParamInfo<Param>& info) {
  return info.param.name;
}

TEST(IssueSteps, Issue3732_ChildMovesIntoANewElementAndBack) {
  SourceView view = OpenView(InSvg(R"(<g id="p"><rect id="held"/><path id="rest"/></g>)"));
  SVGDocument& document = view.document();
  SVGElement parent = Find(document, "#p");
  const SVGElement held = Find(document, "#held");

  SVGElement wrapper = NewElement(document, "g");
  EXPECT_THAT(wrapper.appendChild(held), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg(R"(<g id="p"><path id="rest"/></g>)")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  EXPECT_THAT(parent.insertBefore(held, Find(document, "#rest")), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg(R"(<g id="p"><rect id="held"/><path id="rest"/></g>)")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  EXPECT_THAT(parent.appendChild(NewElement(document, "circle")), Succeeds());
  EXPECT_THAT(view.sourceText(),
              Eq(InSvg(R"(<g id="p"><rect id="held"/><path id="rest"/><circle/></g>)")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

struct MoveCase {
  std::string name;
  /// Moves the elements `#a` and `#r` with the help of a new group.
  void (*move)(SVGElement root, SVGElement group, const SVGElement& a, const SVGElement& r);
  std::string expected;  ///< Content of the root element afterwards.

  friend std::ostream& operator<<(std::ostream& os, const MoveCase& param) {
    return os << param.name;
  }
};

class MoveIntoNewGroupTest : public testing::TestWithParam<MoveCase> {};

TEST_P(MoveIntoNewGroupTest, IsWritten) {
  SourceView view = OpenView(InSvg(R"(<g id="a"/><rect id="r"/>)"));
  SVGDocument& document = view.document();

  GetParam().move(document.svgElement(), NewElement(document, "g"), Find(document, "#a"),
                  Find(document, "#r"));

  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().expected)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Issue3732, MoveIntoNewGroupTest,
    testing::Values(MoveCase{"BothThenTheGroup",
                             [](SVGElement root, SVGElement group, const SVGElement& a,
                                const SVGElement& r) {
                               EXPECT_THAT(group.appendChild(a), Succeeds());
                               EXPECT_THAT(group.appendChild(r), Succeeds());
                               EXPECT_THAT(root.appendChild(group), Succeeds());
                             },
                             R"(<g><g id="a"/><rect id="r"/></g>)"},
                    MoveCase{"OneThenTheGroup",
                             [](SVGElement root, SVGElement group, const SVGElement& a,
                                const SVGElement&) {
                               EXPECT_THAT(group.appendChild(a), Succeeds());
                               EXPECT_THAT(root.appendChild(group), Succeeds());
                             },
                             R"(<rect id="r"/><g><g id="a"/></g>)"},
                    MoveCase{"OneAndBack",
                             [](SVGElement root, SVGElement group, const SVGElement& a,
                                const SVGElement&) {
                               EXPECT_THAT(group.appendChild(a), Succeeds());
                               EXPECT_THAT(root.appendChild(a), Succeeds());
                             },
                             R"(<rect id="r"/><g id="a"/>)"}),
    CaseName<MoveCase>);

TEST(IssueSteps, Issue3732_ParentThatLostItsOnlyChildAcceptsAnother) {
  SourceView view = OpenView(InSvg(R"(<g id="p"><rect/></g>)"));
  SVGDocument& document = view.document();
  SVGElement wrapper = NewElement(document, "g");

  EXPECT_THAT(wrapper.appendChild(Find(document, "rect")), Succeeds());
  EXPECT_THAT(Find(document, "#p").appendChild(NewElement(document, "circle")), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(InSvg(R"(<g id="p"><circle/></g>)")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// The parameter tells whether the elements have IDs.
class RemovedXmlNodeTest : public testing::TestWithParam<bool> {
protected:
  /// Remove the first element through its XML node, and type an element in front of the second.
  void SetUp() override {
    old_.remove();
    ASSERT_THAT(view_.sourceText(), Eq(InSvg(second_)));
    ASSERT_THAT(ApplyToPane(view_, {second_, "<circle/>" + second_}), IsAccepted());
    ASSERT_THAT(view_.sourceText(), Eq(InSvg("<circle/>" + second_)));
  }

  const std::string id_ = GetParam() ? "id" : "class";
  const std::string second_ = "<rect " + id_ + "=\"b\"/>";
  SourceView view_ = OpenView(InSvg("<rect " + id_ + "=\"a\"/>" + second_));
  /// Keeps the element while it is not in the document.
  const SVGElement held_ = Find(view_.document(), "rect");
  xml::XMLNode old_ = XmlNode(held_);
};

TEST_P(RemovedXmlNodeTest, HasNoSourceToRemove) {
  const std::string source(view_.sourceText());
  EXPECT_THAT(old_.getNodeLocation(), Eq(std::nullopt));

  (void)view_.document().removeElement(held_);
  old_.remove();

  EXPECT_THAT(view_.sourceText(), Eq(source));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

TEST_P(RemovedXmlNodeTest, IsWrittenOnceWhenItIsAddedAgain) {
  EXPECT_THAT(XmlNode(view_.document().svgElement()).appendChild(old_), Succeeds());
  old_.setAttribute("x", "1");

  EXPECT_THAT(view_.sourceText(),
              Eq(InSvg("<circle/>" + second_ + "<rect " + id_ + "=\"a\" x=\"1\"/>")));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Issue3328, RemovedXmlNodeTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "WithId" : "WithoutId";
                         });

/// The second tag is not closed, so the document has no element for it yet.
TEST(IssueSteps, Issue3296_InsertionBesideASplitTagStaysOutsideOfTheNewOne) {
  SourceView view = OpenView(InSvg(R"(<q a="1" b="2"/><r/>)"));
  SVGDocument& document = view.document();
  EXPECT_THAT(ApplyToPane(view, {R"(" b="2"/)", R"("/><b)"}), IsSyntaxDraft());
  ASSERT_THAT(view.paneText(), Eq(InSvg(R"(<q a="1"/><b><r/>)")));

  const bool inserted = document.svgElement()
                            .insertBefore(NewElement(document, "rect"), Find(document, "r"))
                            .has_value();

  // The view can refuse the insertion. Otherwise the element is in the tree and in the source.
  const std::string rect = inserted ? "<rect/>" : "";
  EXPECT_THAT(view.sourceText(), Eq(InSvg(R"(<q a="1" b="2"/>)" + rect + "<r/>")));
  EXPECT_THAT(view.paneText(), Eq(InSvg(R"(<q a="1"/><b>)" + rect + "<r/>")));
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"<r/>", "<r/></b>"}), IsAccepted());
  EXPECT_THAT(document.querySelector("b > r"), Ne(std::nullopt));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

struct StepsCase {
  std::string name;
  std::string content;
  std::vector<TextEdit> edits;  ///< Only the last one makes the text well-formed.
  std::string expected;         ///< Content of the root element afterwards.

  friend std::ostream& operator<<(std::ostream& os, const StepsCase& param) {
    return os << param.name;
  }
};

class RepairedSourceTest : public testing::TestWithParam<StepsCase> {};

TEST_P(RepairedSourceTest, UpdatesTheWholeDocument) {
  SourceView view = OpenView(InSvg(GetParam().content));

  SourceEditResult last;
  for (const TextEdit& edit : GetParam().edits) {
    last = ApplyToPane(view, edit);
  }

  EXPECT_THAT(last, IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().expected)));
  EXPECT_THAT(view.latestDiagnostic(), Eq(std::nullopt));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

/// The edits that select \p oldText and type \p newText over it. \p before is the text in front of
/// it, which must be nowhere else in the pane.
std::vector<TextEdit> TypeOver(const std::string& before, const std::string& oldText,
                               const std::string& newText) {
  std::vector<TextEdit> edits;
  std::string typed = oldText;
  for (std::size_t size = 1; size <= newText.size(); ++size) {
    const std::string next = newText.substr(0, size);
    edits.push_back({before + typed, before + next});
    typed = next;
  }
  return edits;
}

/// Rename the element `#e` from `g` to \p tag, and replace its whole closing tag first.
std::vector<TextEdit> RenameTo(const std::string& tag) {
  return {{" </g>", " </" + tag + ">"}, {"<g id", "<" + tag + " id"}};
}

/// Like \ref RenameTo, with one edit for each character. A `+` is in front of the opening tag, and
/// a `~` in front of the closing tag.
std::vector<TextEdit> TypeRenameTo(const std::string& tag) {
  std::vector<TextEdit> edits = TypeOver("~", "</g>", "</" + tag + ">");
  for (const TextEdit& edit : TypeOver("+", "<g", "<" + tag)) {
    edits.push_back(edit);
  }
  return edits;
}

INSTANTIATE_TEST_SUITE_P(
    Issue3494, RepairedSourceTest,
    testing::Values(StepsCase{
        "QuoteRepairedAfterText",
        R"(<g a="1">x</g><rect/>)",
        {{R"("1">)", R"("1>)"}, {"x</g>", "x<</g>"}, {"x<</g>", "x</g>"}, {R"("1>)", R"("1">)"}},
        R"(<g a="1">x</g><rect/>)"}),
    CaseName<StepsCase>);

INSTANTIATE_TEST_SUITE_P(
    Issue3631, RepairedSourceTest,
    testing::Values(StepsCase{"RenamedToDefs",
                              R"(<g id="e"> <rect width="8"/> </g><circle r="3"/>)",
                              RenameTo("defs"),
                              R"(<defs id="e"> <rect width="8"/> </defs><circle r="3"/>)"},
                    StepsCase{"RenamedToLink",
                              R"(<g id="e"> <rect width="8"/> </g><circle r="3"/>)",
                              RenameTo("a"),
                              R"(<a id="e"> <rect width="8"/> </a><circle r="3"/>)"},
                    StepsCase{"InsideAnotherGroup",
                              R"(<g><g id="e"> <rect width="8"/> </g></g><circle r="3"/>)",
                              RenameTo("defs"),
                              R"(<g><defs id="e"> <rect width="8"/> </defs></g><circle r="3"/>)"},
                    StepsCase{"TypedOver",
                              R"(+<g id="e"> <rect width="8"/>~</g><circle r="3"/>)",
                              TypeRenameTo("defs"),
                              R"(+<defs id="e"> <rect width="8"/>~</defs><circle r="3"/>)"}),
    CaseName<StepsCase>);

struct SplitCase {
  std::string name;
  std::string content;   ///< Has an element with the ID `t`.
  TextEdit split;        ///< Ends `#t` and starts another element.
  std::string expected;  ///< Content of the root element without `#t`.

  friend std::ostream& operator<<(std::ostream& os, const SplitCase& param) {
    return os << param.name;
  }
};

class SplitElementTest : public testing::TestWithParam<SplitCase> {};

TEST_P(SplitElementTest, IsRemovedWithoutTheNextOne) {
  SourceView view = OpenView(InSvg(GetParam().content));
  EXPECT_THAT(ApplyToPane(view, GetParam().split), IsAccepted());

  Find(view.document(), "#t").remove();

  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().expected)));
  EXPECT_THAT(view.document().querySelector("#u"), Ne(std::nullopt));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Issue3703, SplitElementTest,
    testing::Values(SplitCase{"EmptyText",
                              R"(<text id="t">a<tspan/>b</text>)",
                              {"b</", R"(b</text><text id="u"></)"},
                              R"(<text id="u"></text>)"},
                    SplitCase{"TextWithContent",
                              R"(<text id="t">a<tspan/>b</text>)",
                              {"b</", R"(b</text><text id="u"><tspan/>c</)"},
                              R"(<text id="u"><tspan/>c</text>)"},
                    SplitCase{"Group",
                              R"(<g id="t"><rect/><path/></g>)",
                              {"<path/>", R"(<path/></g><g id="u"><rect/>)"},
                              R"(<g id="u"><rect/></g>)"}),
    CaseName<SplitCase>);

struct BrokenEndCase {
  std::string name;
  std::string replaced;  ///< Part of `</title></svg>` that the first edit replaces by `<`.

  friend std::ostream& operator<<(std::ostream& os, const BrokenEndCase& param) {
    return os << param.name;
  }
};

struct ChangeCase {
  std::string name;
  void (*change)(SVGDocument& document, SVGElement title);
  std::string expected;  ///< Content of the root element afterwards.

  friend std::ostream& operator<<(std::ostream& os, const ChangeCase& param) {
    return os << param.name;
  }
};

using BrokenEndParam = std::tuple<BrokenEndCase, ChangeCase>;

class UndoneEditOfTheRootEndTest : public testing::TestWithParam<BrokenEndParam> {};

TEST_P(UndoneEditOfTheRootEndTest, KeepsTheSourceOfTheElement) {
  const auto& [broken, changed] = GetParam();
  const std::string source = InSvg(R"(<title id="t">q</title>)");
  SourceView view = OpenView(source);
  const SVGElement title = Find(view.document(), "#t");
  const std::size_t start = source.find(broken.replaced);
  ASSERT_THAT(start, Ne(std::string::npos));

  EXPECT_THAT(view.applyEdit(SourceEdit{
                  .start = start, .end = start + broken.replaced.size(), .replacement = "<"}),
              IsSyntaxDraft());
  EXPECT_THAT(view.applyEdit(
                  SourceEdit{.start = start, .end = start + 1, .replacement = broken.replaced}),
              IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(view.latestDiagnostic(), Eq(std::nullopt));

  changed.change(view.document(), title);

  EXPECT_THAT(view.sourceText(), Eq(InSvg(changed.expected)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Issue3706, UndoneEditOfTheRootEndTest,
    testing::Combine(
        testing::Values(BrokenEndCase{"BothTagStarts", "</title></"},
                        BrokenEndCase{"WithoutTheFirstBracket", "/title></"},
                        BrokenEndCase{"WithoutTheLastSlash", "</title><"}),
        testing::Values(ChangeCase{"SetTextContent",
                                   [](SVGDocument&, SVGElement title) {
                                     EXPECT_THAT(title.setTextContent("x"), Succeeds());
                                   },
                                   R"(<title id="t">x</title>)"},
                        ChangeCase{"SetAttribute",
                                   [](SVGDocument&, SVGElement title) {
                                     EXPECT_THAT(title.setAttribute("class", "c"), Succeeds());
                                   },
                                   R"(<title id="t" class="c">q</title>)"},
                        ChangeCase{"Remove", [](SVGDocument&, SVGElement title) { title.remove(); },
                                   ""},
                        ChangeCase{"SetElementTextContent",
                                   [](SVGDocument& document, SVGElement title) {
                                     EXPECT_TRUE(
                                         document.setElementTextContent(title, "x").applied);
                                   },
                                   R"(<title id="t">x</title>)"})),
    [](const testing::TestParamInfo<BrokenEndParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
    });

struct SetterCase {
  std::string name;
  std::string content;  ///< The only element does not have the attribute.
  void (*set)(SVGElement element);
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const SetterCase& param) {
    return os << param.name;
  }
};

class SetterTest : public testing::TestWithParam<SetterCase> {};

TEST_P(SetterTest, AddsTheAttributeToTheSource) {
  SourceView view = OpenView(InSvg(GetParam().content));

  GetParam().set(view.document().svgElement().firstChild().value());

  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().expected)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Issue3279, SetterTest,
    testing::Values(SetterCase{"SetId", "<rect/>", [](SVGElement element) { element.setId("b"); },
                               R"(<rect id="b"/>)"},
                    SetterCase{"SetClassName", "<rect/>",
                               [](SVGElement element) { element.setClassName("b"); },
                               R"(<rect class="b"/>)"},
                    SetterCase{"SetStyle", "<rect/>",
                               [](SVGElement element) { element.setStyle("fill:lime"); },
                               R"(<rect style="fill:lime"/>)"},
                    SetterCase{"SetHref", "<use/>",
                               [](SVGElement element) {
                                 element.cast<SVGUseElement>().setHref("#a");
                               },
                               R"(<use href="#a"/>)"}),
    CaseName<SetterCase>);

TEST(IssueSteps, Issue3279_UpdateStyleChangesTheSource) {
  SourceView view = OpenView(InSvg(R"(<rect style="fill: red"/><path/>)"));
  SVGDocument& document = view.document();

  for (const std::string_view selector : {"rect", "path"}) {
    SCOPED_TRACE(selector);
    SVGElement element = Find(document, selector);
    const std::string before(view.sourceText());
    element.updateStyle("stroke: blue");
    EXPECT_THAT(view.sourceText(), Ne(before));
    EXPECT_THAT(element.getAttribute("style"), Ne(std::nullopt));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  }
}

/// Children of a parent in a document with a source, or in one that was built without a source.
class ValidMoveTest : public testing::TestWithParam<bool> {
protected:
  ValidMoveTest() {
    if (GetParam()) {
      view_ = OpenView(InSvg("<rect/><circle/><path/>"));
      return;
    }
    for (const std::string_view tag : {"rect", "circle", "path"}) {
      EXPECT_THAT(built_.svgElement().appendChild(NewElement(built_, tag)), Succeeds());
    }
  }

  SVGDocument& document() { return view_ ? view_->document() : built_; }

  void expectChildren(const std::vector<std::string>& expected) {
    std::vector<std::string> actual;
    for (std::optional<SVGElement> child = document().svgElement().firstChild(); child;
         child = child->nextSibling()) {
      actual.push_back(child->tagName().toString());
    }
    EXPECT_THAT(actual, Eq(expected));
    if (view_) {
      EXPECT_THAT(DifferencesFromFreshParse(*view_, 0), IsEmpty());
    }
  }

private:
  SVGDocument built_;
  std::optional<SourceView> view_;
};

TEST_P(ValidMoveTest, InsertBeforeItselfChangesNothing) {
  const SVGElement circle = Find(document(), "circle");
  EXPECT_THAT(document().svgElement().insertBefore(circle, circle), Succeeds());
  expectChildren({"rect", "circle", "path"});
}

TEST_P(ValidMoveTest, NextSiblingReplacesAnElement) {
  const SVGElement circle = Find(document(), "circle");
  EXPECT_THAT(document().svgElement().replaceChild(circle, Find(document(), "rect")), Succeeds());
  expectChildren({"circle", "path"});
}

TEST_P(ValidMoveTest, CycleBetweenNewElementsIsAnError) {
  SVGElement outer = NewElement(document(), "g");
  SVGElement inner = NewElement(document(), "g");
  EXPECT_THAT(outer.appendChild(inner), Succeeds());

  EXPECT_THAT(inner.appendChild(outer), IsDomError(DomErrorType::HierarchyRequestError));

  EXPECT_THAT(outer.parentElement(), Eq(std::nullopt));
  EXPECT_THAT(inner.parentElement(), Optional(IsElement(outer)));
  EXPECT_THAT(inner.firstChild(), Eq(std::nullopt));
  expectChildren({"rect", "circle", "path"});
}

INSTANTIATE_TEST_SUITE_P(Issue3458, ValidMoveTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "WithSource" : "WithoutSource";
                         });

/// A way to remove many elements in one change.
struct RemoveManyCase {
  std::string name;
  std::string item;  ///< Source that is repeated in the group `#p`.
  /// Removes some of the rectangles.
  void (*remove)(SVGDocument& document, const std::vector<SVGElement>& rects);

  friend std::ostream& operator<<(std::ostream& os, const RemoveManyCase& param) {
    return os << param.name;
  }
};

/// Every second element of \p elements.
std::vector<SVGElement> EverySecond(const std::vector<SVGElement>& elements) {
  std::vector<SVGElement> result;
  for (std::size_t i = 0; i < elements.size(); i += 2) {
    result.push_back(elements[i]);
  }
  return result;
}

class RemoveManyTest : public testing::TestWithParam<RemoveManyCase> {};

TEST_P(RemoveManyTest, VisitsEachSiblingAFewTimes) {
  for (const std::size_t count : {std::size_t(100), std::size_t(400)}) {
    SCOPED_TRACE(testing::Message() << count << " elements");
    std::string items;
    for (std::size_t i = 0; i < count; ++i) {
      items += GetParam().item;
    }
    SourceView view = OpenView(InSvg(R"(<g id="p">)" + items + "</g>"));
    SVGDocument& document = view.document();
    const std::vector<SVGElement> rects = document.querySelectorAll("rect");
    ASSERT_THAT(rects, testing::SizeIs(count));

    GetParam().remove(document, rects);

    EXPECT_THAT(document.querySelectorAll("rect"), testing::SizeIs(testing::Lt(count)));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
    EXPECT_TRUE(view.verifyLengthSumsForTesting());
    EXPECT_THAT(view.siblingsVisitedForTesting(), testing::Le(4 * count));
  }
}

INSTANTIATE_TEST_SUITE_P(
    Issue3412, RemoveManyTest,
    testing::Values(
        RemoveManyCase{"EverySecond", "<rect/>",
                       [](SVGDocument& document, const std::vector<SVGElement>& rects) {
                         EXPECT_TRUE(document.removeElements(EverySecond(rects)).applied);
                       }},
        RemoveManyCase{"EverySecondFromTheEnd", "<rect/>",
                       [](SVGDocument& document, const std::vector<SVGElement>& rects) {
                         const std::vector<SVGElement> reversed(rects.rbegin(), rects.rend());
                         EXPECT_TRUE(document.removeElements(EverySecond(reversed)).applied);
                       }},
        RemoveManyCase{"TheChildOfEachGroup", "<g><rect/></g>",
                       [](SVGDocument& document, const std::vector<SVGElement>& rects) {
                         EXPECT_TRUE(document.removeElements(rects).applied);
                       }},
        RemoveManyCase{"SetTextContent", "<rect/>",
                       [](SVGDocument& document, const std::vector<SVGElement>&) {
                         EXPECT_THAT(Find(document, "#p").setTextContent(""), Succeeds());
                       }}),
    CaseName<RemoveManyCase>);

}  // namespace
}  // namespace donner::svg::source
