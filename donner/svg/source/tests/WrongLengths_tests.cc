/// @file
/// Edits of a document whose stored source lengths are wrong. The lengths are changed behind the
/// back of the view, because no edit may do so.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <limits>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/FileOffset.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/NodeLengths.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

std::string Source() {
  return "<!--c-->" +
         InSvg("<a/><g id=\"p\"><rect id=\"r\" x=\"1\"/><text>words</text></g><b y=\"1\"/>");
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return selector == "svg" ? document.svgElement() : document.querySelector(selector).value();
}

struct WrongLength {
  std::string name;
  void (*change)(SourceNodeLengths& lengths);

  friend std::ostream& operator<<(std::ostream& os, const WrongLength& param) {
    return os << param.name;
  }
};

struct ChangedNode {
  std::string name;
  std::string selector;

  friend std::ostream& operator<<(std::ostream& os, const ChangedNode& param) {
    return os << param.name;
  }
};

/// Open \ref Source and change the lengths of the element \p node.
SourceView OpenWithWrongLength(const ChangedNode& node, const WrongLength& wrong) {
  SourceView view = OpenView(Source());
  const SVGElement element = Find(view.document(), node.selector);
  wrong.change(view.document().registry().get<SourceNodeLengths>(element.entityHandle().entity()));
  return view;
}

/// Lengths that cannot fit into the text.
std::vector<WrongLength> TooLargeLengths() {
  return {{"TotalBehindTheText", [](SourceNodeLengths& lengths) { lengths.totalBytes += 1000; }},
          {"TotalOverflows",
           [](SourceNodeLengths& lengths) {
             lengths.totalBytes = std::numeric_limits<std::size_t>::max() - 3;
           }},
          {"OpeningTagBehindTheText",
           [](SourceNodeLengths& lengths) { lengths.openingTagBytes += 1000; }},
          {"ClosingTagOverflows", [](SourceNodeLengths& lengths) {
             lengths.closingTagBytes = std::numeric_limits<std::size_t>::max() - 3;
           }}};
}

std::vector<WrongLength> AllWrongLengths() {
  std::vector<WrongLength> result = TooLargeLengths();
  result.push_back(
      {"TotalOneTooLarge", [](SourceNodeLengths& lengths) { lengths.totalBytes += 1; }});
  result.push_back(
      {"TotalOneTooSmall", [](SourceNodeLengths& lengths) { lengths.totalBytes -= 1; }});
  result.push_back({"TotalZero", [](SourceNodeLengths& lengths) { lengths.totalBytes = 0; }});
  result.push_back(
      {"OpeningTagTooSmall", [](SourceNodeLengths& lengths) { lengths.openingTagBytes = 1; }});
  return result;
}

struct PaneCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const PaneCase& param) {
    return os << param.name;
  }
};

using PaneParam = std::tuple<ChangedNode, WrongLength, PaneCase>;

class PaneEditWithWrongLengthsTest : public testing::TestWithParam<PaneParam> {};

/// The edit itself is never lost or put at another place. The edits inside the group after it find
/// what the first edit did not need.
TEST_P(PaneEditWithWrongLengthsTest, ChangesTheRightText) {
  const auto& [node, wrong, param] = GetParam();
  SourceView view = OpenWithWrongLength(node, wrong);
  const SVGElement rect = Find(view.document(), "#r");
  std::string text = Source();
  for (const TextEdit& edit :
       {param.edit, TextEdit{"id=\"r\"", "id=\"r\" z=\"1\""}, TextEdit{"</text>", "!</text>"}}) {
    text = ApplyToText(text, edit);
    EXPECT_THAT(ApplyToPane(view, edit, /*whileTyping=*/true), IsAccepted());
    ASSERT_THAT(view.paneText(), Eq(text));
  }
  EXPECT_THAT(view.document().querySelector("#r"), Optional(IsElement(rect)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, PaneEditWithWrongLengthsTest,
    testing::Combine(testing::Values(ChangedNode{"Root", "svg"}, ChangedNode{"Group", "#p"},
                                     ChangedNode{"Rect", "#r"}, ChangedNode{"Text", "text"}),
                     testing::ValuesIn(AllWrongLengths()),
                     testing::Values(PaneCase{"Attribute", {"x=\"1\"", "x=\"22\""}},
                                     PaneCase{"Text", {"words", "new"}},
                                     PaneCase{"NewElement", {"<text>", "<path/><text>"}},
                                     PaneCase{"ElementBehind", {"y=\"1\"", "y=\"22\""}},
                                     PaneCase{"RootTag", {"<svg ", "<svg id=\"s\" "}},
                                     PaneCase{"BehindTheRoot", {"</svg>", "</svg><!--d-->"}},
                                     PaneCase{"InFrontOfTheRoot", {"<!--c-->", "<!--longer-->"}})),
    [](const testing::TestParamInfo<PaneParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name + "_" +
             std::get<2>(info.param).name;
    });

struct CanvasCase {
  std::string name;
  /// Change the element with the ID `r`.
  void (*change)(SVGDocument& document, SVGElement& rect);

  friend std::ostream& operator<<(std::ostream& os, const CanvasCase& param) {
    return os << param.name;
  }
};

using CanvasParam = std::tuple<ChangedNode, WrongLength, CanvasCase>;

class CanvasChangeWithWrongLengthsTest : public testing::TestWithParam<CanvasParam> {};

/// The change is refused, and neither the text nor the element changes.
TEST_P(CanvasChangeWithWrongLengthsTest, ChangesNothing) {
  const auto& [node, wrong, param] = GetParam();
  SourceView view = OpenWithWrongLength(node, wrong);
  SVGElement rect = Find(view.document(), "#r");

  param.change(view.document(), rect);

  EXPECT_THAT(view.sourceText(), Eq(Source()));
  EXPECT_THAT(rect.getAttribute("x"), Optional(Eq("1")));
  EXPECT_THAT(rect.firstChild(), Eq(std::nullopt));
  EXPECT_THAT(rect.parentElement(), Optional(IsElement(Find(view.document(), "#p"))));
}

INSTANTIATE_TEST_SUITE_P(
    Changes, CanvasChangeWithWrongLengthsTest,
    testing::Combine(
        testing::Values(ChangedNode{"Root", "svg"}, ChangedNode{"Rect", "#r"}),
        testing::ValuesIn(TooLargeLengths()),
        testing::Values(
            CanvasCase{"NewAttribute",
                       [](SVGDocument&, SVGElement& rect) {
                         EXPECT_THAT(rect.setAttribute("z", "1"), Not(Succeeds()));
                       }},
            CanvasCase{"ChangedAttribute",
                       [](SVGDocument&, SVGElement& rect) {
                         EXPECT_THAT(rect.setAttribute("x", "2"), Not(Succeeds()));
                       }},
            CanvasCase{"RemovedAttribute",
                       [](SVGDocument&, SVGElement& rect) { rect.removeAttribute("x"); }},
            CanvasCase{"NewChild",
                       [](SVGDocument& document, SVGElement& rect) {
                         const SVGElement child =
                             SVGElement::CreateElement(document, "title").value();
                         EXPECT_THAT(rect.appendChild(child), Not(Succeeds()));
                       }},
            CanvasCase{"Removed", [](SVGDocument&, SVGElement& rect) { rect.remove(); }})),
    [](const testing::TestParamInfo<CanvasParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name + "_" +
             std::get<2>(info.param).name;
    });

/// An empty tag has room for `<`, a name, `/` and `>`. The end of a shorter one lies in front of
/// the element.
TEST(WrongLengths, ChildOfAnElementWithATooShortTagIsRefused) {
  SourceView view = OpenWithWrongLength(
      {"Rect", "#r"}, {"OneByte", [](SourceNodeLengths& lengths) { lengths.openingTagBytes = 1; }});
  const SVGElement child = SVGElement::CreateElement(view.document(), "title").value();
  EXPECT_THAT(Find(view.document(), "#r").appendChild(child), Not(Succeeds()));
  EXPECT_THAT(view.sourceText(), Eq(Source()));
}

/// No lengths fit if a node is missing. While the user types, the edits stay drafts. Then the whole
/// text is read, which puts the node back and keeps all others.
TEST(WrongLengths, EditsOfATreeWithoutOneElementAreDraftsUntilAPause) {
  SourceView view = OpenView(Source());
  const SVGElement rect = Find(view.document(), "#r");
  const Entity missing = Find(view.document(), "a").entityHandle().entity();
  Registry& registry = view.document().registry();
  registry.get<donner::components::TreeComponent>(missing).remove(registry);

  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"2\""}, /*whileTyping=*/true), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"y=\"1\"", "y=\"2\""}, /*whileTyping=*/true), IsSyntaxDraft());

  EXPECT_THAT(view.sourceText(), Eq(Source()));
  EXPECT_THAT(view.document().querySelector("#r"), Optional(IsElement(rect)));
  EXPECT_THAT(rect.getAttribute("x"), Optional(Eq("1")));

  EXPECT_THAT(view.retryDrafts(), Eq(2u));
  EXPECT_THAT(view.document().querySelector("#r"), Optional(IsElement(rect)));
  EXPECT_THAT(rect.getAttribute("x"), Optional(Eq("2")));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

/// The positions that a node reports are inside of the text, or it reports none.
class PositionsWithWrongLengthsTest
    : public testing::TestWithParam<std::tuple<ChangedNode, WrongLength>> {
protected:
  static void ExpectInside(const std::optional<SourceRange>& range, std::size_t size) {
    if (range) {
      EXPECT_THAT(range->end.offset, Optional(testing::Le(size)));
      EXPECT_THAT(range->start.offset, Optional(testing::Le(range->end.offset.value())));
    }
  }
};

TEST_P(PositionsWithWrongLengthsTest, AreInsideTheText) {
  const auto& [node, wrong] = GetParam();
  const SourceView view = OpenWithWrongLength(node, wrong);
  const std::size_t size = view.sourceText().size();
  for (const std::string_view selector : {"svg", "a", "#p", "#r", "text", "b"}) {
    SCOPED_TRACE(selector);
    SVGDocument document = view.document();
    const xml::XMLNode checked =
        xml::XMLNode::TryCast(Find(document, selector).entityHandle()).value();
    ExpectInside(checked.getNodeLocation(), size);
    ExpectInside(checked.getOpeningTagLocation(), size);
    ExpectInside(checked.getClosingTagLocation(), size);
    ExpectInside(checked.getValueLocation(), size);
  }
}

INSTANTIATE_TEST_SUITE_P(
    Nodes, PositionsWithWrongLengthsTest,
    testing::Combine(testing::Values(ChangedNode{"Root", "svg"}, ChangedNode{"Group", "#p"},
                                     ChangedNode{"Rect", "#r"}, ChangedNode{"Text", "text"}),
                     testing::ValuesIn(AllWrongLengths())),
    [](const testing::TestParamInfo<PositionsWithWrongLengthsTest::ParamType>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
    });

}  // namespace
}  // namespace donner::svg::source
