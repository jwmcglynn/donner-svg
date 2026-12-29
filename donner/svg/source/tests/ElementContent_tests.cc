/// @file
/// Content of elements that are created, or removed and inserted again, with a source view open.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/css/Color.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/properties/PaintServer.h"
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

void SetStyleContents(SVGElement element, std::string_view text) {
  element.cast<SVGStyleElement>().setContents(text);
}

/// An element type and the setter that gives a new element its content.
struct SetterCase {
  std::string name;
  std::string tag;
  std::string content;
  void (*set)(SVGElement element, std::string_view text);

  friend std::ostream& operator<<(std::ostream& os, const SetterCase& param) {
    return os << param.name;
  }
};

/// When a new element gets its content, and where it is inserted.
enum class Order { SetThenInsert, InsertThenSet, SetThenInsertInNewGroup };

std::ostream& operator<<(std::ostream& os, Order order) {
  switch (order) {
    case Order::SetThenInsert: return os << "SetThenInsert";
    case Order::InsertThenSet: return os << "InsertThenSet";
    case Order::SetThenInsertInNewGroup: return os << "SetThenInsertInNewGroup";
  }
  return os;
}

class NewElementContentTest : public testing::TestWithParam<std::tuple<SetterCase, Order>> {};

TEST_P(NewElementContentTest, IsWritten) {
  const auto& [param, order] = GetParam();
  SourceView view = OpenView(InSvg("<rect/>"));
  SVGDocument& document = view.document();
  SVGElement parent = document.svgElement();
  SVGElement element = NewElement(document, param.tag);

  if (order != Order::InsertThenSet) {
    param.set(element, param.content);
  }
  if (order == Order::SetThenInsertInNewGroup) {
    SVGElement group = NewElement(document, "g");
    EXPECT_THAT(group.appendChild(element), Succeeds());
    EXPECT_THAT(parent.appendChild(group), Succeeds());
  } else {
    EXPECT_THAT(parent.appendChild(element), Succeeds());
  }
  if (order == Order::InsertThenSet) {
    param.set(element, param.content);
  }

  const std::string markup = "<" + param.tag + ">" + param.content + "</" + param.tag + ">";
  EXPECT_THAT(view.sourceText(),
              Eq(InSvg(order == Order::SetThenInsertInNewGroup ? "<rect/><g>" + markup + "</g>"
                                                               : "<rect/>" + markup)));
  EXPECT_THAT(element.textContent(), Eq(param.content));
  const css::RGBA expectedFill =
      param.tag == "style" ? css::RGBA(0, 0xFF, 0, 0xFF) : css::RGBA(0, 0, 0, 0xFF);
  EXPECT_THAT(Find(document, "rect").getComputedStyle().fill.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(expectedFill)))));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Setters, NewElementContentTest,
    testing::Combine(testing::Values(SetterCase{"StyleContents", "style", "rect { fill: lime }",
                                                SetStyleContents},
                                     SetterCase{"Style", "style", "rect { fill: lime }", SetText},
                                     SetterCase{"Text", "text", "hello", SetText},
                                     SetterCase{"Title", "title", "hello", SetText},
                                     SetterCase{"Desc", "desc", "hello", SetText},
                                     SetterCase{"Metadata", "metadata", "hello", SetText}),
                     testing::Values(Order::SetThenInsert, Order::InsertThenSet,
                                     Order::SetThenInsertInNewGroup)),
    [](const testing::TestParamInfo<NewElementContentTest::ParamType>& info) {
      return std::get<0>(info.param).name + testing::PrintToString(std::get<1>(info.param));
    });

TEST(ElementContent, RemoveElementsKeepsItForALaterInsertion) {
  const std::string text =
      "<text id=\"e\">One<tspan>two</tspan>three<tspan>four</tspan>five</text>";
  SourceView view = OpenView(InSvg(text + "<g id=\"to\"/>"));
  const SVGElement element = Find(view.document(), "#e");

  EXPECT_THAT(view.document().removeElements(std::array{element}).applied, Eq(true));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g id=\"to\"/>")));
  EXPECT_THAT(Find(view.document(), "#to").appendChild(element), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g id=\"to\">" + text + "</g>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// Appending an empty text does not replace the text nodes that the caller may hold.
TEST(ElementContent, HeldTextNodeCanBeChangedAfterAnEmptyTextIsAppended) {
  SourceView view = OpenView(InSvg("<text id=\"e\">old</text>"));
  SVGElement element = Find(view.document(), "#e");
  xml::XMLNode held = xml::XMLNode::TryCast(element.entityHandle()).value().firstChild().value();

  element.cast<SVGTextElement>().appendText("");
  held.setValue("tree");

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text id=\"e\">tree</text>")));
  EXPECT_THAT(element.textContent(), Eq("tree"));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
