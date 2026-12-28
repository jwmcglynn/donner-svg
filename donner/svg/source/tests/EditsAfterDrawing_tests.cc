/// @file
/// Edits after a `<use>` was drawn: the elements that drawing adds below it are not in the source.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;

std::string Source() {
  return InSvg(
      "<defs><g id=\"shape\"><rect width=\"10\" height=\"10\"/></g></defs>"
      "<g id=\"p\"><rect id=\"old\"/><use id=\"host\" href=\"#shape\"> </use></g>"
      "<g id=\"to\"/>");
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// Build what drawing needs, which adds the elements below `<use>`.
void PrepareDrawing(SVGDocument& document) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
}

struct AfterDrawingCase {
  std::string name;
  void (*edit)(SourceView& view);

  friend std::ostream& operator<<(std::ostream& os, const AfterDrawingCase& param) {
    return os << param.name;
  }
};

class EditAfterDrawingTest : public testing::TestWithParam<AfterDrawingCase> {};

/// The result is the same as without drawing.
TEST_P(EditAfterDrawingTest, IgnoresElementsThatAreNotInTheSource) {
  SourceView undrawn = OpenView(Source());
  GetParam().edit(undrawn);

  SourceView view = OpenView(Source());
  PrepareDrawing(view.document());
  const Entity host = Find(view.document(), "#host").entityHandle().entity();
  const auto& tree = view.document().registry().get<donner::components::TreeComponent>(host);
  ASSERT_THAT(tree.firstChild(), Ne(tree.lastChild())) << "Drawing added nothing below <use>.";
  const std::uint64_t revision = view.document().handle()->revision();

  GetParam().edit(view);

  EXPECT_THAT(view.sourceText(), Ne(Source()));
  EXPECT_THAT(view.sourceText(), Eq(undrawn.sourceText()));
  EXPECT_THAT(DescribeRanges(view), Eq(DescribeRanges(undrawn)));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, EditAfterDrawingTest,
    testing::Values(
        AfterDrawingCase{"SourceAttributeOfUse",
                         [](SourceView& view) {
                           EXPECT_THAT(ApplyToPane(view, {"id=\"host\"", "id=\"host\" x=\"5\""}),
                                       IsAccepted());
                         }},
        AfterDrawingCase{"SourceTextInUse",
                         [](SourceView& view) {
                           EXPECT_THAT(ApplyToPane(view, {"> </use>", "><title>t</title></use>"}),
                                       IsAccepted());
                         }},
        AfterDrawingCase{"SourceElementNextToUse",
                         [](SourceView& view) {
                           EXPECT_THAT(
                               ApplyToPane(view, {"<rect id=\"old\"/>", "<circle id=\"new\"/>"}),
                               IsAccepted());
                         }},
        AfterDrawingCase{"CanvasAttributeOfUse",
                         [](SourceView& view) {
                           EXPECT_THAT(Find(view.document(), "#host").setAttribute("x", "5"),
                                       Succeeds());
                         }},
        AfterDrawingCase{"CanvasInsertIntoUse",
                         [](SourceView& view) {
                           const SVGElement title =
                               SVGElement::CreateElement(view.document(), "title").value();
                           EXPECT_THAT(Find(view.document(), "#host").appendChild(title),
                                       Succeeds());
                         }},
        AfterDrawingCase{"CanvasInsertNextToUse",
                         [](SourceView& view) {
                           const SVGElement path =
                               SVGElement::CreateElement(view.document(), "path").value();
                           EXPECT_THAT(Find(view.document(), "#p").appendChild(path), Succeeds());
                         }},
        AfterDrawingCase{
            "CanvasMoveUse",
            [](SourceView& view) {
              EXPECT_THAT(Find(view.document(), "#to").appendChild(Find(view.document(), "#host")),
                          Succeeds());
            }},
        AfterDrawingCase{
            "CanvasMoveParentOfUse",
            [](SourceView& view) {
              EXPECT_THAT(Find(view.document(), "#to").appendChild(Find(view.document(), "#p")),
                          Succeeds());
            }},
        AfterDrawingCase{"CanvasInsertIntoOtherGroup",
                         [](SourceView& view) {
                           const SVGElement path =
                               SVGElement::CreateElement(view.document(), "path").value();
                           EXPECT_THAT(Find(view.document(), "#to").appendChild(path), Succeeds());
                         }},
        AfterDrawingCase{
            "CanvasInsertBeforeUse",
            [](SourceView& view) {
              const SVGElement path = SVGElement::CreateElement(view.document(), "path").value();
              EXPECT_THAT(
                  Find(view.document(), "#p").insertBefore(path, Find(view.document(), "#host")),
                  Succeeds());
            }},
        AfterDrawingCase{"CanvasRemoveUse",
                         [](SourceView& view) { Find(view.document(), "#host").remove(); }}),
    [](const testing::TestParamInfo<AfterDrawingCase>& info) { return info.param.name; });

/// Drawing alone changes nothing that the source knows about.
TEST(EditsAfterDrawing, DrawingKeepsTheSourceRanges) {
  SourceView view = OpenView(Source());
  const auto before = DescribeRanges(view);
  PrepareDrawing(view.document());
  EXPECT_THAT(DescribeRanges(view), Eq(before));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

/// Content of a `<use>` in the source.
struct UseContentCase {
  std::string name;
  std::string content;

  friend std::ostream& operator<<(std::ostream& os, const UseContentCase& param) {
    return os << param.name;
  }
};

class DrawnUseTest : public testing::TestWithParam<UseContentCase> {
protected:
  std::string use_ = "<use id=\"host\" href=\"#shape\">" + GetParam().content + "</use>";
  SourceView view_ = OpenView(InSvg("<defs><rect id=\"shape\" width=\"10\" height=\"10\"/></defs>" +
                                    use_ + "<g id=\"to\"/>"));

  xml::XMLNode host() {
    return xml::XMLNode::TryCast(Find(view_.document(), "#host").entityHandle()).value();
  }

  /// Names and values of the children of `<use>`.
  std::vector<std::string> children() {
    std::vector<std::string> result;
    for (auto child = host().firstChild(); child; child = child->nextSibling()) {
      result.push_back(child->tagName().toString() + ":" +
                       std::string(child->value().value_or("")));
    }
    return result;
  }
};

TEST_P(DrawnUseTest, HasTheXmlTreeOfTheSource) {
  const std::vector<std::string> before = children();
  const std::optional<SourceRange> valueRange = host().getValueLocation();
  const std::string written = xml::WriteXmlNode(host()).value();

  PrepareDrawing(view_.document());

  EXPECT_THAT(children(), Eq(before));
  EXPECT_THAT(host().getValueLocation(), Eq(valueRange));
  EXPECT_THAT(xml::WriteXmlNode(host()), HoldsValue(Eq(written)));
}

/// An insertion at the place that the element has already is no change.
TEST_P(DrawnUseTest, StaysInPlace) {
  PrepareDrawing(view_.document());
  SVGElement title = SVGElement::CreateElement(view_.document(), "title").value();
  SVGElement use = Find(view_.document(), "#host");
  EXPECT_THAT(use.appendChild(title), Succeeds());
  const std::string inserted(view_.sourceText());
  EXPECT_THAT(use.appendChild(title), Succeeds());
  EXPECT_THAT(view_.sourceText(), Eq(inserted));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());

  EXPECT_THAT(view_.document().svgElement().insertBefore(use, Find(view_.document(), "#to")),
              Succeeds());
  EXPECT_THAT(view_.sourceText(), Eq(inserted));
}

/// The source of the inserted `<use>` has only the content that it had before drawing.
TEST_P(DrawnUseTest, CanBeInsertedAgain) {
  PrepareDrawing(view_.document());
  SVGElement use = Find(view_.document(), "#host");
  use.remove();
  EXPECT_THAT(Find(view_.document(), "#to").appendChild(use), Succeeds());
  EXPECT_THAT(children(), testing::SizeIs(testing::Le(1u)));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Contents, DrawnUseTest,
    testing::Values(UseContentCase{"Empty", ""}, UseContentCase{"Text", "text"},
                    UseContentCase{"Spaces", "  "}, UseContentCase{"Comment", "<!--c-->"}),
    [](const testing::TestParamInfo<UseContentCase>& info) { return info.param.name; });

/// Elements that were made for drawing and whose element does not exist anymore.
int CountStaleInstances(SVGDocument& document) {
  Registry& registry = document.registry();
  int count = 0;
  for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
    count += registry.valid(shadow.lightEntity) ? 0 : 1;
  }
  return count;
}

struct MaskCase {
  std::string name;
  std::string replacement;
  bool queryFirst = false;  ///< Read a style between the edit and the drawing.

  friend std::ostream& operator<<(std::ostream& os, const MaskCase& param) {
    return os << param.name;
  }
};

class RemovedMaskTest : public testing::TestWithParam<MaskCase> {};

/// A mask that contains its own users is replaced in the source, and then drawn.
TEST_P(RemovedMaskTest, LeavesNothingOfItsDrawing) {
  const std::string mask =
      "<mask id=\"e1\"><marker id=\"e2\" markerWidth=\"4\" markerHeight=\"4\">"
      "<a id=\"e3\" mask=\"url(#e1)\"></a><defs id=\"e4\"></defs></marker>"
      "<rect id=\"e5\" width=\"8\" height=\"6\" mask=\"url(#e1)\"></rect></mask>";
  SourceView view = OpenView(InSvg("<style></style>" + mask));
  PrepareDrawing(view.document());
  PrepareDrawing(view.document());

  EXPECT_THAT(ApplyToPane(view, {mask, GetParam().replacement}), IsAccepted());
  if (GetParam().queryFirst) {
    (void)view.document().svgElement().getComputedStyle();
  }
  PrepareDrawing(view.document());

  EXPECT_THAT(CountStaleInstances(view.document()), Eq(0));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, RemovedMaskTest,
    testing::Values(MaskCase{"Removed", "", false}, MaskCase{"RemovedAndQueried", "", true},
                    MaskCase{"Replaced", "<rect width=\"3\" height=\"3\"/>", false},
                    MaskCase{"ReplacedAndQueried", "<rect width=\"3\" height=\"3\"/>", true}),
    [](const testing::TestParamInfo<MaskCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
