/// @file
/// Operations that must leave the source text alone: drawing animated values, and insertions of an
/// element where it already is.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// An element with one attribute that is animated from 0 to 2 seconds.
struct AnimationCase {
  std::string name;
  std::string markup;     ///< Has `$value` in the attribute, and `$animation` in the content.
  std::string value;      ///< Value in the source, which is drawn after 2 seconds.
  std::string animation;  ///< Animation element.
  std::string sampled;    ///< Value that is drawn after 1 second.

  /// A whole document with \p shownValue in the attribute, and \p content in the element.
  std::string document(const std::string& shownValue, const std::string& content) const {
    const std::string body =
        ApplyToText(ApplyToText(markup, {"$value", shownValue}), {"$animation", content});
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">" + body +
           "</svg>";
  }

  friend std::ostream& operator<<(std::ostream& os, const AnimationCase& param) {
    return os << param.name;
  }
};

class DrawnAnimationTest : public testing::TestWithParam<AnimationCase> {};

/// An animated value is drawn, but it is not a change of the document.
TEST_P(DrawnAnimationTest, IsNotWrittenToTheSource) {
  const AnimationCase& param = GetParam();
  const std::string source = param.document(param.value, param.animation);
  SourceView view = OpenView(source);
  const ViewState before = StateOf(view);
  const std::uint64_t version = view.sourceVersion();

  for (const double time : {1.0, 3.0, 1.0}) {
    SCOPED_TRACE(time);
    view.document().setTime(time);
    SourceView expected = OpenView(param.document(time < 2 ? param.sampled : param.value, ""));
    editor::tests::CompareBitmapToBitmap(RenderDocumentWithActiveBackend(view.document()),
                                         RenderDocumentWithActiveBackend(expected.document()),
                                         "drawn-animation-" + param.name,
                                         editor::tests::PixelmatchIdentityParams());

    EXPECT_THAT(view.sourceText(), Eq(source));
    EXPECT_THAT(view.paneText(), Eq(source));
    EXPECT_THAT(view.sourceVersion(), Eq(version));
    EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
    EXPECT_THAT(view.takePendingByteDeltas(), IsEmpty());
  }

  // Edits made while an animated value is shown do not write that value either.
  const TextEdit edit{"id=\"e\"", "id=\"e\" class=\"c\""};
  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#e").setAttribute("class", "d"), Succeeds());
  EXPECT_THAT(view.sourceText(),
              Eq(ApplyToText(source, {"id=\"e\"", "id=\"e\" class=\"d\""})));
}

INSTANTIATE_TEST_SUITE_P(
    Attributes, DrawnAnimationTest,
    testing::Values(
        AnimationCase{"Width", "<rect id=\"e\" width=\"$value\" height=\"16\">$animation</rect>",
                      "4", "<animate attributeName=\"width\" from=\"4\" to=\"12\" dur=\"2s\"/>",
                      "8"},
        AnimationCase{"Fill",
                      "<rect id=\"e\" width=\"16\" height=\"16\" fill=\"$value\">$animation</rect>",
                      "red", "<set attributeName=\"fill\" to=\"lime\" dur=\"2s\"/>", "lime"},
        AnimationCase{"PathData", "<path id=\"e\" d=\"$value\">$animation</path>",
                      "M2 2L6 2L6 6L2 6Z",
                      "<set attributeName=\"d\" to=\"M2 2L10 2L10 10L2 10Z\" dur=\"2s\"/>",
                      "M2 2L10 2L10 10L2 10Z"},
        AnimationCase{"EmptyPathData", "<path id=\"e\" d=\"$value\">$animation</path>",
                      "M2 2L6 2L6 6L2 6Z", "<set attributeName=\"d\" to=\"\" dur=\"2s\"/>", ""},
        AnimationCase{"Transform",
                      "<rect id=\"e\" transform=\"$value\" width=\"4\" height=\"16\">$animation"
                      "</rect>",
                      "translate(0)",
                      "<animateTransform attributeName=\"transform\" type=\"translate\" from=\"0\" "
                      "to=\"8\" dur=\"2s\"/>",
                      "translate(4)"},
        AnimationCase{"ReferenceOfUse",
                      "<defs><rect id=\"a\" width=\"4\" height=\"16\"/>"
                      "<rect id=\"b\" x=\"8\" width=\"4\" height=\"16\"/></defs>"
                      "<use id=\"e\" href=\"$value\">$animation</use>",
                      "#a", "<set attributeName=\"href\" to=\"#b\" dur=\"2s\"/>", "#b"},
        AnimationCase{"GradientStop",
                      "<linearGradient id=\"g\"><stop id=\"e\" offset=\"0\" stop-color=\"$value\">"
                      "$animation</stop></linearGradient>"
                      "<rect width=\"16\" height=\"16\" fill=\"url(#g)\"/>",
                      "red", "<set attributeName=\"stop-color\" to=\"lime\" dur=\"2s\"/>", "lime"},
        AnimationCase{"FilterPrimitive",
                      "<filter id=\"f\"><feFlood id=\"e\" flood-color=\"$value\">$animation"
                      "</feFlood></filter>"
                      "<rect width=\"8\" height=\"8\" filter=\"url(#f)\"/>",
                      "red", "<set attributeName=\"flood-color\" to=\"lime\" dur=\"2s\"/>",
                      "lime"}),
    [](const testing::TestParamInfo<AnimationCase>& info) { return info.param.name; });

/// The parameter tells whether the parent was removed before.
class InsertionAtTheSamePlaceTest : public testing::TestWithParam<bool> {};

TEST_P(InsertionAtTheSamePlaceTest, ChangesNothing) {
  SourceView view = OpenView(InSvg("<g id=\"p\"><rect/><circle/></g>"));
  SVGElement parent = Find(view.document(), "#p");
  const SVGElement rect = Find(view.document(), "rect");
  const SVGElement circle = Find(view.document(), "circle");
  if (GetParam()) {
    parent.remove();
  }
  (void)view.takePendingByteDeltas();
  const ViewState before = StateOf(view);

  EXPECT_THAT(parent.insertBefore(rect, rect), Succeeds());
  EXPECT_THAT(parent.replaceChild(rect, rect), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
  EXPECT_THAT(view.takePendingByteDeltas(), IsEmpty());
  EXPECT_THAT(parent.firstChild(), testing::Optional(IsElement(rect)));
  EXPECT_THAT(parent.lastChild(), testing::Optional(IsElement(circle)));
}

INSTANTIATE_TEST_SUITE_P(Parents, InsertionAtTheSamePlaceTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "Removed" : "InTheDocument";
                         });

}  // namespace
}  // namespace donner::svg::source
