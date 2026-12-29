/// @file
/// Insertions and moves that a document with a source view refuses. They must change nothing.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ostream>
#include <span>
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

/// An attempt to insert an element at limits that the document exceeds.
struct Attempt {
  std::string name;
  bool removed = false;  ///< Whether the element was removed from the document before.
  TreeLimits limits;

  friend std::ostream& operator<<(std::ostream& os, const Attempt& param) {
    return os << param.name;
  }
};

/// The attempts that are refused. A move adds no nodes and no attributes, so only the depth can
/// refuse it. A removed element adds its own again.
const std::vector<Attempt>& RefusedAttempts() {
  static const std::vector<Attempt> kAttempts = {
      {.name = "Moved_DepthLimit", .limits = {.depth = 0}},
      {.name = "Removed_NodeLimit", .removed = true, .limits = {.nodes = 1}},
      {.name = "Removed_DepthLimit", .removed = true, .limits = {.depth = 0}},
      {.name = "Removed_AttributeLimit", .removed = true, .limits = {.attributes = 1}},
  };
  return kAttempts;
}

std::string PictureContent() {
  return "<text id=\"text\">a<tspan id=\"span\">b</tspan>c</text>"
         "<g id=\"group\" fill=\"red\"><rect id=\"child\" width=\"8\" height=\"8\"/></g>"
         "<g id=\"to\"/><rect id=\"last\" x=\"10\" width=\"4\" height=\"4\"/>";
}

/// A place for an element. The insertion adds nodes and attributes if the element is not in the
/// document.
struct PlaceCase {
  std::string name;
  std::string selector;  ///< The element, or empty for a new one.
  Result (*insert)(SVGDocument& document, const SVGElement& element);

  friend std::ostream& operator<<(std::ostream& os, const PlaceCase& param) {
    return os << param.name;
  }
};

Result AppendToRoot(SVGDocument& document, const SVGElement& element) {
  return document.svgElement().appendChild(element);
}

const std::vector<PlaceCase>& Places() {
  static const std::vector<PlaceCase> kPlaces = {
      {"AppendSpan", "#span", AppendToRoot},
      {"AppendOnlyChild", "#child", AppendToRoot},
      {"InsertBefore", "#child",
       [](SVGDocument& document, const SVGElement& element) {
         return document.svgElement().insertBefore(element, Find(document, "#last"));
       }},
      {"ReplaceChild", "#group",
       [](SVGDocument& document, const SVGElement& element) {
         return document.svgElement().replaceChild(element, Find(document, "#to"));
       }},
      {"AppendNewElement", "",
       [](SVGDocument& document, const SVGElement& element) {
         return Find(document, "#group").appendChild(element);
       }},
  };
  return kPlaces;
}

/// The element for \p place in \p document. It is removed first if \p removed is set.
SVGElement ElementFor(SVGDocument& document, const PlaceCase& place, bool removed) {
  if (place.selector.empty()) {
    SVGElement line = SVGElement::CreateElement(document, "line").value();
    EXPECT_THAT(line.setAttribute("x2", "5"), Succeeds());
    return line;
  }
  SVGElement element = Find(document, place.selector);
  if (removed) {
    element.remove();
  }
  return element;
}

struct InsertionWithoutGrowth {
  std::string name;
  Result (*insert)(SVGDocument& document);
  TreeLimits limits;

  friend std::ostream& operator<<(std::ostream& os, const InsertionWithoutGrowth& param) {
    return os << param.name;
  }
};

struct InsertionCase {
  std::string name;
  Result (*insert)(SVGDocument& document);
  DomErrorType error;  ///< Expected error.

  friend std::ostream& operator<<(std::ostream& os, const InsertionCase& param) {
    return os << param.name;
  }
};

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

/// The removed elements that something still uses.
std::size_t CountDetachedRoots(SourceView& view) {
  return view.document().handle()->detachedNodeState().detachedRoots.entities().size();
}

/// Expect that \p insert is refused with \p error, and that \p view and its picture stay the same.
void ExpectNoChange(SourceView& view, const std::function<Result()>& insert, DomErrorType error,
                    const std::string& name) {
  const RendererBitmap picture = RenderDocumentWithActiveBackend(view.document());
  const ViewState before = StateOf(view);
  const std::size_t detachedRoots = CountDetachedRoots(view);

  EXPECT_THAT(insert(), IsDomError(error));

  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
  EXPECT_THAT(CountDetachedRoots(view), Eq(detachedRoots));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  editor::tests::CompareBitmapToBitmap(RenderDocumentWithActiveBackend(view.document()), picture,
                                       "refused-insertion-" + name,
                                       editor::tests::PixelmatchIdentityParams());
}

using RefusedParam = std::tuple<PlaceCase, Attempt>;

class InsertionAtALimitTest : public testing::TestWithParam<RefusedParam> {};

TEST_P(InsertionAtALimitTest, ChangesNothing) {
  const PlaceCase& place = std::get<0>(GetParam());
  const Attempt& attempt = std::get<1>(GetParam());
  SourceView view = OpenView(InSvg(PictureContent()));
  std::optional<SVGElement> element = ElementFor(view.document(), place, attempt.removed);
  SetLimits(view.document(), attempt.limits);

  ExpectNoChange(
      view, [&] { return place.insert(view.document(), *element); }, DomErrorType::OperationError,
      place.name + "-" + attempt.name);

  element.reset();
  EXPECT_THAT(CountDetachedRoots(view), Eq(0u));
}

TEST_P(InsertionAtALimitTest, WorksWithoutTheLimit) {
  const PlaceCase& place = std::get<0>(GetParam());
  const Attempt& attempt = std::get<1>(GetParam());
  SourceView expected = OpenView(InSvg(PictureContent()));
  EXPECT_THAT(
      place.insert(expected.document(), ElementFor(expected.document(), place, attempt.removed)),
      Succeeds());
  SourceView view = OpenView(InSvg(PictureContent()));
  const SVGElement element = ElementFor(view.document(), place, attempt.removed);
  SetLimits(view.document(), attempt.limits);
  EXPECT_THAT(place.insert(view.document(), element), Not(Succeeds()));
  SetLimits(view.document(), {});

  EXPECT_THAT(place.insert(view.document(), element), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(expected.sourceText()));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Limits, InsertionAtALimitTest,
                         testing::Combine(testing::ValuesIn(Places()),
                                          testing::ValuesIn(RefusedAttempts())),
                         [](const testing::TestParamInfo<RefusedParam>& info) {
                           return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
                         });

/// The document can have more nodes and attributes than the limits allow, because it got them
/// without a view. A change that adds none is still possible then.
class ChangeWithoutGrowthTest : public testing::TestWithParam<InsertionWithoutGrowth> {};

TEST_P(ChangeWithoutGrowthTest, WorksOverTheLimit) {
  SourceView expected = OpenView(InSvg(PictureContent()));
  EXPECT_THAT(GetParam().insert(expected.document()), Succeeds());
  SourceView view = OpenView(InSvg(PictureContent()));
  SetLimits(view.document(), GetParam().limits);

  EXPECT_THAT(GetParam().insert(view.document()), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(expected.sourceText()));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, ChangeWithoutGrowthTest,
    testing::Values(
        InsertionWithoutGrowth{
            "MoveOfASpan",
            [](SVGDocument& document) { return AppendToRoot(document, Find(document, "#span")); },
            {.nodes = 1, .attributes = 1}},
        InsertionWithoutGrowth{"MoveInFrontOfAnother",
                               [](SVGDocument& document) {
                                 return document.svgElement().insertBefore(Find(document, "#child"),
                                                                           Find(document, "#last"));
                               },
                               {.nodes = 1, .attributes = 1}},
        InsertionWithoutGrowth{"MoveThatReplacesAnother",
                               [](SVGDocument& document) {
                                 return document.svgElement().replaceChild(Find(document, "#child"),
                                                                           Find(document, "#last"));
                               },
                               {.nodes = 1, .attributes = 1}},
        InsertionWithoutGrowth{"NewElementThatReplacesAnother",
                               [](SVGDocument& document) {
                                 return document.svgElement().replaceChild(
                                     SVGElement::CreateElement(document, "line").value(),
                                     Find(document, "#last"));
                               },
                               {.nodes = 1, .attributes = 1}},
        InsertionWithoutGrowth{"NewElementWithoutAttributes",
                               [](SVGDocument& document) {
                                 return AppendToRoot(
                                     document, SVGElement::CreateElement(document, "line").value());
                               },
                               {.attributes = 1}}),
    [](const testing::TestParamInfo<InsertionWithoutGrowth>& info) { return info.param.name; });

class InsertionAtAWrongPlaceTest : public testing::TestWithParam<InsertionCase> {};

TEST_P(InsertionAtAWrongPlaceTest, ChangesNothing) {
  SourceView view = OpenView(InSvg(PictureContent()));

  ExpectNoChange(
      view, [&] { return GetParam().insert(view.document()); }, GetParam().error, GetParam().name);

  EXPECT_THAT(CountDetachedRoots(view), Eq(0u));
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

using ContentParam = std::tuple<ContentCase, Attempt>;

class RefusedContentTest : public testing::TestWithParam<ContentParam> {
protected:
  SourceView view_ = OpenView(InSvg("<g id=\"from\">" + written() + "</g><g id=\"to\"/>"));
  SVGElement element_ = Find(view_.document(), "#e");

  static std::string written() {
    const ContentCase& content = std::get<0>(GetParam());
    return "<" + content.tag + " id=\"e\">" + content.content + "</" + content.tag + ">";
  }

  void SetUp() override {
    if (std::get<1>(GetParam()).removed) {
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
    SetLimits(view_.document(), std::get<1>(GetParam()).limits);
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
        testing::ValuesIn(RefusedAttempts())),
    [](const testing::TestParamInfo<ContentParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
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
  SetLimits(view.document(), {.depth = 2});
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

/// Each element of a replacement must be in the document of the view, also if the other document
/// has an element with the same entity, or one with an entity that this document does not have.
TEST(RefusedReplacement, WithAnElementOfAnotherDocument) {
  SourceView view = OpenView(InSvg("<g id=\"a\"/>"));
  SVGDocument document = view.document();
  std::string otherSource = "<g id=\"a\"/>";
  for (int i = 0; i < 50; ++i) {
    otherSource += "<g/>";
  }
  SVGDocument other = OpenView(InSvg(otherSource + "<g id=\"last\"/>")).document();
  const SVGElement root = document.svgElement();
  const SVGElement original = Find(document, "#a");
  const ViewState before = StateOf(view);

  const Replacements cases = {
      {.parent = other.svgElement(),
       .original = original,
       .replacement = NewElement(document, "path")},
      {.parent = root, .original = Find(other, "#a"), .replacement = NewElement(document, "path")},
      {.parent = root,
       .original = Find(other, "#last"),
       .replacement = NewElement(document, "path")},
      {.parent = root, .original = original, .replacement = NewElement(other, "path")},
  };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_THAT(view.replaceElements(std::span(cases).subspan(i, 1)),
                IsDomError(DomErrorType::WrongDocumentError));
    EXPECT_THAT(StateOf(view), Eq(before));
  }
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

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
