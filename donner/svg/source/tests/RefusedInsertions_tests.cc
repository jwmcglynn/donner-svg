/// @file
/// Insertions and moves that a document with a source view refuses. They must change nothing.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

using Result = Expected<void, DomError>;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// Limits of the size of the document.
struct TreeLimits {
  std::string name;
  std::uint64_t nodes = 1000;
  int depth = 1000;
  std::uint64_t attributes = 1000;

  friend std::ostream& operator<<(std::ostream& os, const TreeLimits& param) {
    return os << param.name;
  }
};

/// Set the limits of \p document, which only later changes check.
void SetLimits(SVGDocument& document, const TreeLimits& limits) {
  auto& context = document.registry().ctx().get<xml::components::XMLDocumentContext>();
  context.maximumSourceEditTreeNodes = limits.nodes;
  context.maximumSourceEditTreeDepth = limits.depth;
  context.maximumSourceEditTotalAttributes = limits.attributes;
}

/// Limits that every document of this file exceeds.
const std::vector<TreeLimits>& LowLimits() {
  static const std::vector<TreeLimits> kLimits = {
      {.name = "NodeLimit", .nodes = 1},
      {.name = "DepthLimit", .depth = 0},
      {.name = "AttributeLimit", .attributes = 1},
  };
  return kLimits;
}

std::string PictureContent() {
  return "<text id=\"text\">a<tspan id=\"span\">b</tspan>c</text>"
         "<g id=\"group\" fill=\"red\"><rect id=\"child\" width=\"8\" height=\"8\"/></g>"
         "<g id=\"to\"/><rect id=\"last\" x=\"10\" width=\"4\" height=\"4\"/>";
}

struct InsertionCase {
  std::string name;
  Result (*insert)(SVGDocument& document);
  std::optional<DomErrorType> error = std::nullopt;  ///< Expected error, if the case is about it.

  friend std::ostream& operator<<(std::ostream& os, const InsertionCase& param) {
    return os << param.name;
  }
};

const std::vector<InsertionCase>& Insertions() {
  static const std::vector<InsertionCase> kInsertions = {
      {"AppendSpan",
       [](SVGDocument& document) {
         return document.svgElement().appendChild(Find(document, "#span"));
       }},
      {"AppendOnlyChild",
       [](SVGDocument& document) {
         return document.svgElement().appendChild(Find(document, "#child"));
       }},
      {"InsertBefore",
       [](SVGDocument& document) {
         return document.svgElement().insertBefore(Find(document, "#child"),
                                                   Find(document, "#last"));
       }},
      {"ReplaceChild",
       [](SVGDocument& document) {
         return document.svgElement().replaceChild(Find(document, "#child"),
                                                   Find(document, "#last"));
       }},
      {"AppendNewElement",
       [](SVGDocument& document) {
         return Find(document, "#group")
             .appendChild(SVGElement::CreateElement(document, "line").value());
       }},
  };
  return kInsertions;
}

const std::vector<InsertionCase>& WrongPlaces() {
  static const std::vector<InsertionCase> kInsertions = {
      {"InsertBeforeAChildOfAnotherParent",
       [](SVGDocument& document) {
         return document.svgElement().insertBefore(Find(document, "#span"),
                                                   Find(document, "#child"));
       },
       DomErrorType::NotFoundError},
      {"ReplaceAChildOfAnotherParent",
       [](SVGDocument& document) {
         return document.svgElement().replaceChild(Find(document, "#span"),
                                                   Find(document, "#child"));
       },
       DomErrorType::NotFoundError},
      {"InsertIntoGroupBeforeAChildOfAnotherParent",
       [](SVGDocument& document) {
         return Find(document, "#group")
             .insertBefore(Find(document, "#last"), Find(document, "#text"));
       },
       DomErrorType::NotFoundError},
      {"InsertNewElementBeforeAChildOfAnotherParent",
       [](SVGDocument& document) {
         return Find(document, "#group")
             .insertBefore(SVGElement::CreateElement(document, "line").value(),
                           Find(document, "#last"));
       },
       DomErrorType::NotFoundError},
      {"ReplaceInGroupAChildOfAnotherParent",
       [](SVGDocument& document) {
         return Find(document, "#group")
             .replaceChild(Find(document, "#last"), Find(document, "#text"));
       },
       DomErrorType::NotFoundError},
      {"AppendToADescendant",
       [](SVGDocument& document) {
         return Find(document, "#span").appendChild(Find(document, "#text"));
       },
       DomErrorType::HierarchyRequestError},
      {"InsertBeforeInADescendant",
       [](SVGDocument& document) {
         return Find(document, "#child")
             .insertBefore(Find(document, "#group"), Find(document, "#last"));
       },
       DomErrorType::HierarchyRequestError},
      {"AppendToItself",
       [](SVGDocument& document) {
         return Find(document, "#group").appendChild(Find(document, "#group"));
       },
       DomErrorType::HierarchyRequestError},
      {"AppendAnElementOfAnotherDocument",
       [](SVGDocument& document) {
         SourceView other = OpenView(InSvg("<line/>"));
         return document.svgElement().appendChild(Find(other.document(), "line"));
       },
       DomErrorType::WrongDocumentError},
      {"ReplaceByAnElementOfAnotherDocument",
       [](SVGDocument& document) {
         SourceView other = OpenView(InSvg("<line/>"));
         return document.svgElement().replaceChild(Find(other.document(), "line"),
                                                   Find(document, "#last"));
       },
       DomErrorType::WrongDocumentError},
      {"InsertBeforeAnElementOfAnotherDocument",
       [](SVGDocument& document) {
         SourceView other = OpenView(InSvg("<line/>"));
         return document.svgElement().insertBefore(Find(document, "#last"),
                                                   Find(other.document(), "line"));
       },
       DomErrorType::NotFoundError},
      {"RemoveAnElementOfAnotherDocument",
       [](SVGDocument& document) {
         SourceView other = OpenView(InSvg("<line/>"));
         return document.svgElement().removeChild(Find(other.document(), "line"));
       },
       DomErrorType::NotFoundError},
  };
  return kInsertions;
}

/// Expect that \p insertion is refused with \p view as it was, with the same picture.
void ExpectNoChange(SourceView& view, const InsertionCase& insertion) {
  const ViewState before = StateOf(view);

  const Result result = insertion.insert(view.document());
  EXPECT_THAT(result, Not(Succeeds()));
  if (insertion.error) {
    EXPECT_THAT(result, IsDomError(*insertion.error));
  }

  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

using RefusedParam = std::tuple<InsertionCase, TreeLimits>;

class InsertionAtALimitTest : public testing::TestWithParam<RefusedParam> {};

TEST_P(InsertionAtALimitTest, ChangesNothing) {
  const auto& [insertion, limits] = GetParam();
  SourceView view = OpenView(InSvg(PictureContent()));
  const RendererBitmap picture = RenderDocumentWithActiveBackend(view.document());
  SetLimits(view.document(), limits);

  ExpectNoChange(view, insertion);

  EXPECT_THAT(view.document().handle()->detachedNodeState().detachedRoots.entities(), IsEmpty());
  editor::tests::CompareBitmapToBitmap(RenderDocumentWithActiveBackend(view.document()), picture,
                                       "refused-insertion-" + insertion.name + "-" + limits.name,
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_P(InsertionAtALimitTest, WorksWithoutTheLimit) {
  const auto& [insertion, limits] = GetParam();
  SourceView expected = OpenView(InSvg(PictureContent()));
  EXPECT_THAT(insertion.insert(expected.document()), Succeeds());
  SourceView view = OpenView(InSvg(PictureContent()));
  SetLimits(view.document(), limits);
  EXPECT_THAT(insertion.insert(view.document()), Not(Succeeds()));
  SetLimits(view.document(), {});

  EXPECT_THAT(insertion.insert(view.document()), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(expected.sourceText()));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Limits, InsertionAtALimitTest,
                         testing::Combine(testing::ValuesIn(Insertions()),
                                          testing::ValuesIn(LowLimits())),
                         [](const testing::TestParamInfo<RefusedParam>& info) {
                           return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
                         });

class InsertionAtAWrongPlaceTest : public testing::TestWithParam<InsertionCase> {};

TEST_P(InsertionAtAWrongPlaceTest, ChangesNothing) {
  SourceView view = OpenView(InSvg(PictureContent()));
  const RendererBitmap picture = RenderDocumentWithActiveBackend(view.document());

  ExpectNoChange(view, GetParam());

  EXPECT_THAT(view.document().handle()->detachedNodeState().detachedRoots.entities(), IsEmpty());
  editor::tests::CompareBitmapToBitmap(RenderDocumentWithActiveBackend(view.document()), picture,
                                       "refused-insertion-" + GetParam().name,
                                       editor::tests::PixelmatchIdentityParams());
}

INSTANTIATE_TEST_SUITE_P(Places, InsertionAtAWrongPlaceTest, testing::ValuesIn(WrongPlaces()),
                         [](const testing::TestParamInfo<InsertionCase>& info) {
                           return info.param.name;
                         });

struct ContentCase {
  std::string name;
  std::string tag;
  std::string content;

  friend std::ostream& operator<<(std::ostream& os, const ContentCase& param) {
    return os << param.name;
  }
};

using ContentParam = std::tuple<ContentCase, bool, TreeLimits>;

/// The parameters are an element, whether it was removed before, and the limit.
class RefusedContentTest : public testing::TestWithParam<ContentParam> {
protected:
  SourceView view_ = OpenView(InSvg("<g id=\"from\">" + written() + "</g><g id=\"to\"/>"));
  SVGElement element_ = Find(view_.document(), "#e");

  static std::string written() {
    const ContentCase& content = std::get<0>(GetParam());
    return "<" + content.tag + " id=\"e\">" + content.content + "</" + content.tag + ">";
  }

  void SetUp() override {
    if (std::get<1>(GetParam())) {
      element_.remove();
    }
  }

  std::string serialize() const {
    return xml::WriteXmlNode(xml::XMLNode::TryCast(element_.entityHandle()).value()).value();
  }

  std::size_t countNodes() {
    return view_.document().registry().view<donner::components::TreeComponent>().size();
  }

  /// Try to insert the element into `#to`, which is refused.
  void insertAtTheLimit() {
    SetLimits(view_.document(), std::get<2>(GetParam()));
    EXPECT_THAT(Find(view_.document(), "#to").appendChild(element_), Not(Succeeds()));
    SetLimits(view_.document(), {});
  }
};

/// A second attempt is refused like the first one, and the accepted one writes the text once.
TEST_P(RefusedContentTest, IsWrittenOnceAfterwards) {
  const ViewState before = StateOf(view_);
  const std::string tree = serialize();
  const std::optional<SVGElement> parent = element_.parentElement();
  const std::size_t nodes = countNodes();
  for (const std::string_view attempt : {"first", "second"}) {
    SCOPED_TRACE(attempt);
    insertAtTheLimit();
    EXPECT_THAT(view_.sourceText(), Eq(before.sourceText));
    EXPECT_THAT(DescribeRanges(view_), Eq(before.ranges));
    EXPECT_THAT(serialize(), Eq(tree));
    EXPECT_THAT(element_.parentElement(), Eq(parent));
    EXPECT_THAT(countNodes(), Eq(nodes));
  }

  EXPECT_THAT(Find(view_.document(), "#to").appendChild(element_), Succeeds());

  EXPECT_THAT(view_.sourceText(), HasSubstr("<g id=\"to\">" + written() + "</g>"));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

TEST_P(RefusedContentTest, CanBeReplacedAfterwards) {
  insertAtTheLimit();

  EXPECT_THAT(element_.setTextContent("new"), Succeeds());
  EXPECT_THAT(Find(view_.document(), "#to").appendChild(element_), Succeeds());

  const std::string& tag = std::get<0>(GetParam()).tag;
  EXPECT_THAT(view_.sourceText(),
              HasSubstr("<g id=\"to\"><" + tag + " id=\"e\">new</" + tag + "></g>"));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Contents, RefusedContentTest,
    testing::Combine(
        testing::Values(ContentCase{"Text", "text", "a"},
                        ContentCase{"NestedSpans", "text", "a<tspan>b<tspan>c</tspan>d</tspan>e"},
                        ContentCase{"CData", "text", "a<![CDATA[<b>]]><tspan>c</tspan>d"},
                        ContentCase{"Comments", "text",
                                    "<!--w-->a<!--x-->b<tspan>c<!--y--></tspan>d<!--z-->"},
                        ContentCase{"References", "text", "a&amp;&lt;b"},
                        ContentCase{"Stylesheet", "style", "#to{fill:red}"},
                        ContentCase{"Title", "title", "name"}),
        testing::Bool(), testing::ValuesIn(LowLimits())),
    [](const testing::TestParamInfo<ContentParam>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_Removed_" : "_Moved_") +
             std::get<2>(info.param).name;
    });

/// The depth of the target decides, not only the size of the document.
TEST(RefusedInsertions, RemovedElementGoesWhereTheDepthAllowsIt) {
  SourceView view = OpenView(InSvg("<g><g id=\"deep\"/></g><g id=\"a\"><rect/></g>"));
  const SVGElement rect = Find(view.document(), "rect");
  const SVGElement removed = Find(view.document(), "#a");
  EXPECT_THAT(ApplyToPane(view, {"<g id=\"a\"><rect/></g>", ""}), IsAccepted());
  const ViewState before = StateOf(view);
  SetLimits(view.document(), {.depth = 4});

  EXPECT_THAT(Find(view.document(), "#deep").appendChild(removed), Not(Succeeds()));
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));

  EXPECT_THAT(view.document().svgElement().appendChild(removed), Succeeds());
  EXPECT_THAT(view.document().querySelector("svg > #a > rect"), Optional(IsElement(rect)));
  EXPECT_THAT(view.document().handle()->detachedNodeState().detachedRoots.entities(), IsEmpty());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

struct CountCase {
  std::string name;
  std::string content;  ///< Has an empty `#to`, which gets a new element, or the element `#e`.
  TreeLimits limits;    ///< The lowest limits that allow the insertion.

  friend std::ostream& operator<<(std::ostream& os, const CountCase& param) {
    return os << param.name;
  }
};

/// Elements with text or line breaks count as much as other elements.
class CountedNodesTest : public testing::TestWithParam<CountCase> {
protected:
  static Result insert(SourceView& view, const TreeLimits& limits) {
    SetLimits(view.document(), limits);
    const std::optional<SVGElement> existing = view.document().querySelector("#e");
    return Find(view.document(), "#to")
        .appendChild(existing ? *existing
                              : SVGElement::CreateElement(view.document(), "line").value());
  }
};

TEST_P(CountedNodesTest, FitIntoTheLimit) {
  SourceView view = OpenView(InSvg(GetParam().content));
  EXPECT_THAT(insert(view, GetParam().limits), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST_P(CountedNodesTest, AreRefusedAboveTheLimit) {
  TreeLimits limits = GetParam().limits;
  // The other limit is not reached.
  if (limits.nodes < 1000) {
    --limits.nodes;
  } else {
    --limits.depth;
  }
  SourceView view = OpenView(InSvg(GetParam().content));
  const ViewState before = StateOf(view);
  EXPECT_THAT(insert(view, limits), IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
}

INSTANTIATE_TEST_SUITE_P(
    Contents, CountedNodesTest,
    testing::Values(
        CountCase{"NodesOnOneLine", "<g><rect/><g id=\"to\"/></g>", {.nodes = 5}},
        CountCase{"NodesOnTheirOwnLines", "\n<g>\n<rect/>\n<g id=\"to\"/>\n</g>\n", {.nodes = 5}},
        CountCase{"NodesWithText", "<text>a</text><g id=\"to\"/>", {.nodes = 5}},
        CountCase{"NodesWithAnEmptyComment", "<!----><g id=\"to\"/>", {.nodes = 4}},
        CountCase{"DepthOfNewElement", "\n<g>\n<g id=\"to\"/>\n</g>\n", {.depth = 4}},
        CountCase{
            "DepthOfElementWithText", "<g><g id=\"to\"/></g><text id=\"e\">a</text>", {.depth = 4}},
        CountCase{"DepthOfElementsWithTextInAMovedElement",
                  "<g id=\"to\"/><text id=\"e\">a<tspan>b<tspan>c</tspan></tspan></text>",
                  {.depth = 5}}),
    [](const testing::TestParamInfo<CountCase>& info) { return info.param.name; });

/// A child of a removed element stays in it when its move is refused.
TEST(RefusedInsertions, ChildOfARemovedElementStaysInIt) {
  SourceView view =
      OpenView(InSvg("<g id=\"parent\"><g id=\"g\"><text>a<tspan>b</tspan>c</text></g></g>"));
  const std::string source(view.sourceText());
  const SVGElement group = Find(view.document(), "#g");
  const SVGElement text = Find(view.document(), "text");
  const SVGElement span = Find(view.document(), "tspan");
  SVGElement(group).remove();
  SetLimits(view.document(), {.nodes = 1});

  EXPECT_THAT(view.document().svgElement().appendChild(span), Not(Succeeds()));
  EXPECT_THAT(span.parentElement(), Optional(IsElement(text)));
  EXPECT_THAT(view.document().handle()->detachedNodeState().detachedRoots.entities(),
              testing::SizeIs(1));

  SetLimits(view.document(), {});
  EXPECT_THAT(Find(view.document(), "#parent").appendChild(group), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// Text that is added after a refused insertion is written with the next one.
TEST(RefusedInsertions, TextCanBeAppendedAfterwards) {
  SourceView view = OpenView(InSvg("<text id=\"t\">a</text>"));
  SVGElement text = Find(view.document(), "#t");
  text.remove();
  SetLimits(view.document(), {.nodes = 1});
  EXPECT_THAT(view.document().svgElement().appendChild(text), Not(Succeeds()));
  SetLimits(view.document(), {});

  text.cast<SVGTextElement>().appendText("b");
  EXPECT_THAT(view.document().svgElement().appendChild(text), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text id=\"t\">ab</text>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// An element whose move was refused can still be edited in the source, and then be moved.
TEST(RefusedInsertions, SourceCanBeEditedAfterwards) {
  SourceView view = OpenView(InSvg("<text id=\"t\">old</text><g/>"));
  const SVGElement text = Find(view.document(), "#t");
  SetLimits(view.document(), {.nodes = 1});
  EXPECT_THAT(Find(view.document(), "g").appendChild(text), Not(Succeeds()));
  SetLimits(view.document(), {});

  EXPECT_THAT(ApplyToPane(view, {"old", "new"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "g").appendChild(text), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g><text id=\"t\">new</text></g>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// A refused insertion leaves a new element without a parent, so that it can be inserted later.
TEST(RefusedInsertions, NewElementCanBeInsertedLater) {
  SourceView view = OpenView(InSvg("<g id=\"g\"/><rect id=\"last\"/>"));
  const std::string source(view.sourceText());
  SVGElement line = SVGElement::CreateElement(view.document(), "line").value();
  EXPECT_THAT(line.setAttribute("x2", "5"), Succeeds());
  SVGElement group = Find(view.document(), "#g");

  EXPECT_THAT(group.insertBefore(line, Find(view.document(), "#last")), Not(Succeeds()));
  EXPECT_THAT(line.parentElement(), Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), Eq(source));

  EXPECT_THAT(group.appendChild(line), Succeeds());
  EXPECT_THAT(line.parentElement(), Optional(IsElement(group)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

using Replacements = std::vector<SourceView::ElementReplacement>;

struct ReplacementCase {
  std::string name;
  /// Replacements in a document with `#a`, and `#b`, which has the child `#r`.
  Replacements (*make)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const ReplacementCase& param) {
    return os << param.name;
  }
};

SVGElement NewElement(SVGDocument& document, std::string_view tag) {
  return SVGElement::CreateElement(document, tag).value();
}

/// A new element \p tag in \p parent.
SVGElement NewChild(SVGElement parent, std::string_view tag) {
  SVGDocument document = parent.ownerDocument();
  SVGElement child = NewElement(document, tag);
  EXPECT_THAT(parent.appendChild(child), Succeeds());
  return child;
}

class RefusedReplacementTest : public testing::TestWithParam<ReplacementCase> {};

/// Only new elements replace others, each one once, and nothing is replaced inside of them.
TEST_P(RefusedReplacementTest, ChangesNothing) {
  SourceView view = OpenView(InSvg("<g id=\"a\"/><g id=\"b\"><rect id=\"r\"/></g>"));
  const Replacements replacements = GetParam().make(view.document());
  const ViewState before = StateOf(view);

  EXPECT_THAT(view.replaceElements(replacements), IsDomError(DomErrorType::HierarchyRequestError));

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Replacements, RefusedReplacementTest,
    testing::Values(ReplacementCase{"ElementOfTheDocument",
                                    [](SVGDocument& document) -> Replacements {
                                      return {{.parent = document.svgElement(),
                                               .original = Find(document, "#a"),
                                               .replacement = Find(document, "#b")}};
                                    }},
                    ReplacementCase{"ChildOfTheOriginal",
                                    [](SVGDocument& document) -> Replacements {
                                      return {{.parent = document.svgElement(),
                                               .original = Find(document, "#b"),
                                               .replacement = Find(document, "#r")}};
                                    }},
                    ReplacementCase{"RootOfTheDocument",
                                    [](SVGDocument& document) -> Replacements {
                                      return {{.parent = document.svgElement(),
                                               .original = Find(document, "#a"),
                                               .replacement = document.svgElement()}};
                                    }},
                    ReplacementCase{"ElementOfTheDocumentWithAChange",
                                    [](SVGDocument& document) -> Replacements {
                                      return {{.parent = document.svgElement(),
                                               .original = Find(document, "#a"),
                                               .replacement = Find(document, "#b")},
                                              {.parent = Find(document, "#b"),
                                               .original = Find(document, "#r"),
                                               .replacement = NewElement(document, "path")}};
                                    }},
                    ReplacementCase{"SameElementTwice",
                                    [](SVGDocument& document) -> Replacements {
                                      const SVGElement path = NewElement(document, "path");
                                      return {{.parent = document.svgElement(),
                                               .original = Find(document, "#a"),
                                               .replacement = path},
                                              {.parent = document.svgElement(),
                                               .original = Find(document, "#b"),
                                               .replacement = path}};
                                    }},
                    ReplacementCase{"ChildOfAReplacement",
                                    [](SVGDocument& document) -> Replacements {
                                      const SVGElement group = NewElement(document, "g");
                                      const SVGElement circle = NewChild(group, "circle");
                                      return {{.parent = document.svgElement(),
                                               .original = Find(document, "#a"),
                                               .replacement = group},
                                              {.parent = group,
                                               .original = circle,
                                               .replacement = NewElement(document, "path")}};
                                    }},
                    ReplacementCase{"DescendantOfALaterReplacement",
                                    [](SVGDocument& document) -> Replacements {
                                      const SVGElement group = NewElement(document, "g");
                                      const SVGElement inner = NewChild(group, "g");
                                      const SVGElement circle = NewChild(inner, "circle");
                                      return {{.parent = inner,
                                               .original = circle,
                                               .replacement = NewElement(document, "path")},
                                              {.parent = document.svgElement(),
                                               .original = Find(document, "#a"),
                                               .replacement = group}};
                                    }}),
    [](const testing::TestParamInfo<ReplacementCase>& info) { return info.param.name; });

/// A text or a comment has no children, and a name with a space is no name.
TEST(RefusedXmlNodes, ChangeNothing) {
  SourceView view = OpenView(InSvg("<text id=\"t\">a<!--b--></text>"));
  const ViewState before = StateOf(view);
  xml::XMLDocument document = view.document().xmlDocument();
  xml::XMLNode text = xml::XMLNode::TryCast(Find(view.document(), "#t").entityHandle()).value();
  const xml::XMLNode child = xml::XMLNode::CreateElementNode(document, "tspan");

  EXPECT_THAT(text.firstChild()->appendChild(child),
              IsDomError(DomErrorType::HierarchyRequestError));
  EXPECT_THAT(text.lastChild()->appendChild(child),
              IsDomError(DomErrorType::HierarchyRequestError));
  EXPECT_THAT(text.appendChild(xml::XMLNode::CreateElementNode(document, "a b")),
              IsDomError(DomErrorType::InvalidCharacterError));
  text.setAttribute("a b", "c");

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
