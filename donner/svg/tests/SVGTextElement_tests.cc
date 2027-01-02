#include "donner/svg/SVGTextElement.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/OptionalTestUtils.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/css/FontFace.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/components/text/TextPositioningComponent.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using testing::Eq;
using testing::Ne;
using testing::Optional;

namespace donner::svg {

namespace {

constexpr parser::SVGParser::Options kExperimentalOptions = []() {
  parser::SVGParser::Options options;
  options.enableExperimental = true;
  return options;
}();

}  // namespace

// Tests for <text> element parsing and attributes.
TEST(SVGTextElementTests, CreateAndCast) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>("<text />", kExperimentalOptions);
  // Cast to base classes
  EXPECT_THAT(text->tryCast<SVGTextContentElement>(), Ne(std::nullopt));
  EXPECT_THAT(text->tryCast<SVGTextPositioningElement>(), Ne(std::nullopt));
  EXPECT_THAT(text->tryCast<SVGGraphicsElement>(), Ne(std::nullopt));
  EXPECT_THAT(text->tryCast<SVGTextElement>(), Ne(std::nullopt));
}

TEST(SVGTextElementTests, EnabledWithoutExperimental) {
  auto text = instantiateSubtreeElement("<text />");
  EXPECT_THAT(text->tryCast<SVGTextElement>(), Ne(std::nullopt));
}

TEST(SVGTextElementTests, Defaults) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>("<text />", kExperimentalOptions);
  // Default lengthAdjust is Spacing
  EXPECT_THAT(text->lengthAdjust(), testing::Eq(LengthAdjust::Spacing));
  // Default textLength is unset
  EXPECT_THAT(text->textLength(), testing::Eq(std::nullopt));
  // Default positioning lists empty
  EXPECT_THAT(text->x(), testing::Eq(std::nullopt));
  EXPECT_THAT(text->y(), testing::Eq(std::nullopt));
  EXPECT_THAT(text->dx(), testing::Eq(std::nullopt));
  EXPECT_THAT(text->dy(), testing::Eq(std::nullopt));
  EXPECT_THAT(text->rotate(), testing::Eq(std::nullopt));
}

TEST(SVGTextElementTests, PositionAttributes) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>(
      R"(<text x="10 20" y="5 15" dx="1 2" dy="3 4" rotate="0 45 90" />)", kExperimentalOptions);
  // Check first values
  EXPECT_THAT(text->x(), Optional(LengthIs(10.0, Lengthd::Unit::None)));
  EXPECT_THAT(text->y(), Optional(LengthIs(5.0, Lengthd::Unit::None)));
  EXPECT_THAT(text->dx(), Optional(LengthIs(1.0, Lengthd::Unit::None)));
  EXPECT_THAT(text->dy(), Optional(LengthIs(3.0, Lengthd::Unit::None)));
  EXPECT_THAT(text->rotate(), Optional(testing::DoubleNear(0.0, 1e-6)));

  // Check lists
  EXPECT_THAT(text->xList(), testing::ElementsAre(LengthIs(10.0, Lengthd::Unit::None),
                                                  LengthIs(20.0, Lengthd::Unit::None)));
  EXPECT_THAT(text->rotateList(), testing::ElementsAre(0.0, 45.0, 90.0));
}

TEST(SVGTextElementTests, SetAttributeUpdatesPositioningAndInvalidatesTextRoot) {
  SVGDocument document = instantiateSubtree(R"(
    <svg viewBox="0 0 120 40">
      <text id="root" x="1" y="2">A<tspan id="span">BC</tspan></text>
    </svg>
  )",
                                            kExperimentalOptions);

  auto root = document.querySelector("#root")->cast<SVGTextElement>();
  auto span = document.querySelector("#span")->cast<SVGTSpanElement>();
  auto& registry = document.registry();
  const Entity rootEntity = root.unsafeEntityHandle().entity();
  const Entity spanEntity = span.unsafeEntityHandle().entity();

  registry.emplace_or_replace<components::ComputedTextComponent>(rootEntity);
  registry.emplace_or_replace<components::ComputedTextGeometryComponent>(rootEntity);
  registry.remove<components::DirtyFlagsComponent>(rootEntity);

  span.setAttribute("dx", "4px, 5%, 6");
  const auto& positioning = registry.get<components::TextPositioningComponent>(spanEntity);

  EXPECT_THAT(positioning.dx, testing::ElementsAre(LengthIs(4.0, Lengthd::Unit::Px),
                                                   LengthIs(5.0, Lengthd::Unit::Percent),
                                                   LengthIs(6.0, Lengthd::Unit::None)));
  EXPECT_FALSE(registry.any_of<components::ComputedTextComponent>(rootEntity));
  EXPECT_FALSE(registry.any_of<components::ComputedTextGeometryComponent>(rootEntity));
  ASSERT_TRUE(registry.any_of<components::DirtyFlagsComponent>(rootEntity));
  EXPECT_TRUE(registry.get<components::DirtyFlagsComponent>(rootEntity)
                  .test(components::DirtyFlagsComponent::TextGeometry |
                        components::DirtyFlagsComponent::RenderInstance));

  span.setAttribute("dy", "7 8");
  span.setAttribute("rotate", "15, 30");
  const auto& updatedPositioning = registry.get<components::TextPositioningComponent>(spanEntity);
  EXPECT_THAT(updatedPositioning.dy, testing::ElementsAre(LengthIs(7.0, Lengthd::Unit::None),
                                                          LengthIs(8.0, Lengthd::Unit::None)));
  EXPECT_THAT(updatedPositioning.rotateDegrees, testing::ElementsAre(15.0, 30.0));
}

TEST(SVGTextElementTests, SetAttributeRejectsInvalidPositioningLists) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>(R"(<text x="10">ABC</text>)",
                                                          kExperimentalOptions);

  text->setAttribute("x", "20bogus");
  text->setAttribute("rotate", "10deg");

  EXPECT_THAT(text->xList(), testing::IsEmpty());
  EXPECT_THAT(text->rotateList(), testing::IsEmpty());
}

/// @test Math functions are valid list entries, in parsed markup and after an edit. The spaces and
/// commas inside them do not separate entries.
TEST(SVGTextElementTests, MathFunctionsInPositioningLists) {
  constexpr std::pair<std::string_view, std::string_view> kAttributes[] = {
      {"x", "calc(10px + 5px) 3"},
      {"y", "calc(20px)"},
      {"dx", "max(1px, 4px), calc(2 * (1 + 2))"},
      {"dy", "1calc(2)"},
      {"rotate", "calc(45),min(20, 10) calc(1)2"},
  };
  for (const std::string_view element : {"text", "tspan", "a", "textPath"}) {
    SCOPED_TRACE(element);
    const std::string open = "<text><" + std::string(element) + " id=\"target\"";
    const std::string close = ">ABC</" + std::string(element) + "></text>";
    std::string attributes;
    for (const auto& [name, value] : kAttributes) {
      attributes += " " + std::string(name) + "=\"" + std::string(value) + "\"";
    }
    SVGDocument document = instantiateSubtree(open + attributes + close, kExperimentalOptions);
    SVGDocument edited = instantiateSubtree(open + close, kExperimentalOptions);
    SVGElement target = edited.querySelector("#target").value();
    for (const auto& [name, value] : kAttributes) {
      EXPECT_THAT(edited.setElementAttribute(target, name, value).diagnostic.has_value(),
                  testing::Eq(name == "dy"))
          << name;
    }

    for (const SVGElement& result : {document.querySelector("#target").value(), target}) {
      const auto& positioning = result.entityHandle().get<components::TextPositioningComponent>();
      EXPECT_THAT(positioning.x, testing::ElementsAre(LengthIs(15.0, Lengthd::Unit::Px),
                                                      LengthIs(3.0, Lengthd::Unit::None)));
      EXPECT_THAT(positioning.y, testing::ElementsAre(LengthIs(20.0, Lengthd::Unit::Px)));
      EXPECT_THAT(positioning.dx, testing::ElementsAre(LengthIs(4.0, Lengthd::Unit::Px),
                                                       LengthIs(6.0, Lengthd::Unit::None)));
      EXPECT_THAT(positioning.dy, testing::IsEmpty());
      EXPECT_THAT(positioning.rotateDegrees, testing::ElementsAre(45.0, 10.0, 1.0, 2.0));
    }
  }
}

/// The entries that a text positioning attribute gives, in parsed markup and after an edit.
struct PositioningListCase {
  std::string_view value;       //!< Attribute text.
  std::vector<double> entries;  //!< Expected values, empty when the attribute is invalid.
};

void PrintTo(const PositioningListCase& item, std::ostream* os) {
  *os << '"' << item.value << '"';
}

class PositioningListTokensTest : public testing::TestWithParam<PositioningListCase> {};

/// @test The lists are CSS component values, so two numbers need no separator when they cannot be
/// one token, and a comment can stand anywhere between tokens.
TEST_P(PositioningListTokensTest, SplitsLikeCss) {
  const auto& [value, entries] = GetParam();
  for (const std::string_view name : {"x", "y", "dx", "dy", "rotate"}) {
    SCOPED_TRACE(name);
    const std::string attribute = std::string(name) + "=\"";
    SVGDocument parsed = instantiateSubtree(
        "<text id=\"target\" " + attribute + std::string(value) + "\">ABC</text>",
        kExperimentalOptions);
    SVGDocument edited = instantiateSubtree("<text id=\"target\" " + attribute + "7 8\">ABC</text>",
                                            kExperimentalOptions);
    edited.querySelector("#target")->setAttribute(name, value);

    for (SVGDocument* document : {&parsed, &edited}) {
      const auto& positioning = document->querySelector("#target")
                                    ->entityHandle()
                                    .get<components::TextPositioningComponent>();
      if (name == "rotate") {
        EXPECT_THAT(positioning.rotateDegrees, testing::ElementsAreArray(entries));
      } else {
        const auto& list = name == "x"    ? positioning.x
                           : name == "y"  ? positioning.y
                           : name == "dx" ? positioning.dx
                                          : positioning.dy;
        std::vector<testing::Matcher<Lengthd>> lengths;
        for (const double entry : entries) {
          lengths.push_back(LengthIs(entry, Lengthd::Unit::None));
        }
        EXPECT_THAT(list, testing::ElementsAreArray(lengths));
      }
    }
  }
}

INSTANTIATE_TEST_SUITE_P(
    Values, PositioningListTokensTest,
    testing::Values(
        PositioningListCase{"10-5", {10, -5}}, PositioningListCase{"30 10-5", {30, 10, -5}},
        PositioningListCase{"10+5", {10, 5}}, PositioningListCase{"1.5.5", {1.5, 0.5}},
        PositioningListCase{"1e1-5", {10, -5}}, PositioningListCase{"calc(1)-5", {1, -5}},
        PositioningListCase{"1/**/2 /* ) , */ 3", {1, 2, 3}},
        PositioningListCase{"calc(1 /* ) */ + 2) 4", {3, 4}},
        PositioningListCase{"10 /* note", {10}}, PositioningListCase{"calc(1 + 2 /* note", {3}},
        PositioningListCase{"/* note", {}}, PositioningListCase{"10--5", {}},
        PositioningListCase{"10-5x", {}}, PositioningListCase{"10-", {}},
        PositioningListCase{"1) 2", {}}));

/// @test A unit can contain an escape, and a number out of range becomes the largest one.
TEST(SVGTextElementTests, EscapesAndLargeNumbersInPositioningLists) {
  SVGDocument document = instantiateSubtree(
      R"(<text id="target" x="10\px/**/" rotate="1e400">ABC</text>)", kExperimentalOptions);
  const auto& positioning =
      document.querySelector("#target")->entityHandle().get<components::TextPositioningComponent>();
  EXPECT_THAT(positioning.x, testing::ElementsAre(LengthIs(10.0, Lengthd::Unit::Px)));
  EXPECT_THAT(positioning.rotateDegrees, testing::ElementsAre(std::numeric_limits<double>::max()));
}

/// @test An entry nested deeper than the CSS parser allows makes the attribute invalid.
TEST(SVGTextElementTests, NestingLimitInPositioningLists) {
  const auto parseX = [](int depth) {
    std::string value;
    for (int i = 0; i < depth; ++i) {
      value += "calc(";
    }
    value += "4" + std::string(depth, ')') + " 5";
    SVGDocument document = instantiateSubtree("<text id=\"target\" x=\"" + value + "\">ABC</text>");
    return document.querySelector("#target")
        ->entityHandle()
        .get<components::TextPositioningComponent>()
        .x;
  };
  EXPECT_THAT(parseX(10), testing::ElementsAre(LengthIs(4.0, Lengthd::Unit::None),
                                               LengthIs(5.0, Lengthd::Unit::None)));
  EXPECT_THAT(parseX(70), testing::IsEmpty());
}

/// @test One invalid entry makes the whole attribute invalid, in parsed markup and after an edit.
TEST(SVGTextElementTests, InvalidEntryInvalidatesPositioningList) {
  for (const std::string_view element : {"text", "tspan", "a", "textPath"}) {
    SCOPED_TRACE(element);
    const std::string open = "<text><" + std::string(element) + " id=\"target\"";
    const std::string close = ">ABC</" + std::string(element) + "></text>";
    SVGDocument document = instantiateSubtree(
        open + R"( x="1 bogus 9" y="1,2 bogus" dx="bogus 3" dy="4 bogus" rotate="10deg 20")" +
            close,
        kExperimentalOptions);
    SVGDocument edited = instantiateSubtree(
        open + R"( x="1" y="2" dx="3" dy="4" rotate="5")" + close, kExperimentalOptions);
    SVGElement target = edited.querySelector("#target").value();
    target.setAttribute("x", "1 bogus 9");
    target.setAttribute("y", "1,2 bogus");
    target.setAttribute("dx", "bogus 3");
    target.setAttribute("dy", "4 bogus");
    target.setAttribute("rotate", "10deg 20");

    for (const SVGElement& result : {document.querySelector("#target").value(), target}) {
      const auto& positioning = result.entityHandle().get<components::TextPositioningComponent>();
      EXPECT_THAT(positioning.x, testing::IsEmpty());
      EXPECT_THAT(positioning.y, testing::IsEmpty());
      EXPECT_THAT(positioning.dx, testing::IsEmpty());
      EXPECT_THAT(positioning.dy, testing::IsEmpty());
      EXPECT_THAT(positioning.rotateDegrees, testing::IsEmpty());
    }
  }
}

TEST(SVGTextElementTests, TextLengthAndAdjust) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>(
      R"(<text textLength="100" lengthAdjust="spacingAndGlyphs" />)", kExperimentalOptions);
  EXPECT_THAT(text->textLength(), Optional(LengthIs(100.0, Lengthd::Unit::None)));
  EXPECT_THAT(text->lengthAdjust(), testing::Eq(LengthAdjust::SpacingAndGlyphs));
}

/// @test Test that text content is read from child text nodes.
TEST(SVGTextElementTests, TextContentNodes) {
  auto text =
      instantiateSubtreeElementAs<SVGTextElement>("<text>contents</text>", kExperimentalOptions);
  EXPECT_THAT(text->textContent(), ToStringIs("contents"));
}

/// @test Test empty text content.
TEST(SVGTextElementTests, TextContentEmpty) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>("<text></text>", kExperimentalOptions);
  EXPECT_THAT(text->textContent(), ToStringIs(""));
}

/// @test Test text content with leading/trailing/internal whitespace.
TEST(SVGTextElementTests, TextContentWhitespace) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>("<text>  leading and trailing  </text>",
                                                          kExperimentalOptions);
  EXPECT_THAT(text->textContent(), ToStringIs("  leading and trailing  "));

  text = instantiateSubtreeElementAs<SVGTextElement>("<text>internal  whitespace</text>",
                                                     kExperimentalOptions);
  EXPECT_THAT(text->textContent(), ToStringIs("internal  whitespace"));
}

/// @test Test text content within a CDATA section.
TEST(SVGTextElementTests, TextContentCData) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>("<text><![CDATA[CDATA content]]></text>",
                                                          kExperimentalOptions);
  EXPECT_THAT(text->textContent(), ToStringIs("CDATA content"));
}

/// @test Test multiple adjacent text nodes.
TEST(SVGTextElementTests, TextContentMultipleNodes) {
  // Note: The parser implicitly concatenates adjacent text nodes.
  auto text = instantiateSubtreeElementAs<SVGTextElement>("<text>Part1<!-- comment -->Part2</text>",
                                                          kExperimentalOptions);
  EXPECT_THAT(text->textContent(), ToStringIs("Part1Part2"));
}

// Simple rendering test for a single-letter <text> element
TEST(SVGTextElementViewportTests, SimpleLetter) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    GTEST_SKIP() << "Active renderer does not support text rendering";
  }

  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 16 16">
      <text x="5" y="12" font-family="fallback-font" font-size="12px" fill="black">T</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  // In both text tiers the crossbar's bottom edge is at y = 4.49, just above row 4's pixel center,
  // so the aliased snapshot covers a single crossbar row on every backend.
  EXPECT_TRUE(RendererTestUtils::renderToAsciiImage(doc).matchBackend().defaultPattern(R"(
      ................
      ................
      ................
      .....@@@@@@@....
      ........@.......
      ........@.......
      ........@.......
      ........@.......
      ........@.......
      ........@.......
      ........@.......
      ........@.......
      ................
      ................
      ................
      ................
  )"));
}

// Verify that a <text> element with multiple <tspan> children generates multiple
// computed text spans.
TEST(SVGTextElementViewportTests, MultipleTSpansComputed) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    GTEST_SKIP() << "Active renderer does not support text rendering";
  }

  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 16 16">
      <text id="root" x="0" y="12" font-family="fallback-font" font-size="12px" fill="black">
        <tspan>A</tspan><tspan dx="2">B</tspan>
      </text>
    </svg>
  )-",
                                       kExperimentalOptions);

  EXPECT_TRUE(RendererTestUtils::renderToAsciiImage(doc)
                  .matchBackend()
                  .defaultPattern(R"(
      ................
      ................
      ................
      ....@.......@@@@
      ...@@.......@...
      ...@.@......@...
      ..@@.@......@...
      ..@..@......@@@@
      ..@...@.....@...
      .@@@@@@.....@...
      .@....@@....@...
      .@.....@....@@@@
      ................
      ................
      ................
      ................
  )")
                  // Geode's aliased rendering covers one more pixel on the A's right stroke.
                  .geode(R"(
      ................
      ................
      ................
      ....@.......@@@@
      ...@@.......@...
      ...@.@......@...
      ..@@.@......@...
      ..@..@@.....@@@@
      ..@...@.....@...
      .@@@@@@.....@...
      .@....@@....@...
      .@.....@....@@@@
      ................
      ................
      ................
      ................
  )"));
}

TEST(SVGTextElementPublicApiTests, FontVariantCapsDrawsSmallCaps) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = instantiateSubtree(R"svg(
      <style>#cascade { --caps: small-caps; font-variant-caps: var(--caps) }</style>
      <text id="normal" font-size="200">caps</text>
      <text id="variant" font-size="200" style="font-variant: small-caps">caps</text>
      <text id="caps" font-size="200" style="font-variant-caps: small-caps">caps</text>
      <text id="cascade" font-size="200">caps</text>)svg",
                                            kExperimentalOptions);
  const auto length = [&document](std::string_view id) {
    const auto element = document.querySelector(id);
    EXPECT_THAT(element, Optional(testing::_)) << id;
    return element ? element->cast<SVGTextElement>().getComputedTextLength() : 0.0;
  };
  const double smallCaps = length("#variant");
  EXPECT_THAT(smallCaps, testing::Not(testing::DoubleNear(length("#normal"), 1.0)));
  EXPECT_THAT(length("#caps"), testing::DoubleEq(smallCaps));
  EXPECT_THAT(length("#cascade"), testing::DoubleEq(smallCaps));
}

TEST(SVGTextElementPublicApiTests, VerticalTextPathLengthMatchesStraightTextAdvance) {
  for (const std::string_view method : {"align", "stretch"}) {
    for (const bool adjusted : {false, true}) {
      SCOPED_TRACE(method);
      SCOPED_TRACE(adjusted);
      const std::string_view lengthAttributes =
          adjusted ? R"svg(textLength="24" lengthAdjust="spacingAndGlyphs")svg" : "";
      SVGDocument document = instantiateSubtree(
          std::string(R"svg(<path id="p" d="M40 10V180"/>
            <text id="ordinary" writing-mode="vertical-rl" font-size="20">A</text>
            <text id="path" writing-mode="vertical-rl" font-size="20" )svg") +
              std::string(lengthAttributes) + R"svg(><textPath href="#p" method=")svg" +
              std::string(method) + R"svg(">A</textPath></text>)svg",
          kExperimentalOptions);
      const auto ordinaryElement = document.querySelector("#ordinary");
      const auto pathElement = document.querySelector("#path");
      ASSERT_THAT(ordinaryElement, Optional(testing::_));
      ASSERT_THAT(pathElement, Optional(testing::_));
      const auto ordinary = ordinaryElement->cast<SVGTextElement>();
      const auto onPath = pathElement->cast<SVGTextElement>();
      const double advance = adjusted ? 24.0 : ordinary.getComputedTextLength();
      ASSERT_THAT(advance, testing::Gt(0.0));
      EXPECT_THAT(onPath.getComputedTextLength(), testing::DoubleNear(advance, 1e-6));
      EXPECT_THAT(onPath.getSubStringLength(0, 1), Optional(testing::DoubleNear(advance, 1e-6)));
      EXPECT_THAT(onPath.getStartPositionOfChar(0), Optional(Vector2Near(40.0, 10.0)));
      EXPECT_THAT(onPath.getEndPositionOfChar(0), Optional(Vector2Near(40.0, 10.0 + advance)));
    }
  }
}

TEST(SVGTextElementPublicApiTests, AlignEndpointFollowsTheSlopedPathFrame) {
  for (const std::string_view writingMode : {"horizontal-tb", "vertical-rl"}) {
    SCOPED_TRACE(writingMode);
    SVGDocument document = instantiateSubtree(
        std::string("<path id='p' d='M20 20L180 140'/><text id='t' font-size='20' ") +
            "textLength='20' lengthAdjust='spacingAndGlyphs' writing-mode='" +
            std::string(writingMode) + "'><textPath href='#p'>A</textPath></text>",
        kExperimentalOptions);
    auto element = document.querySelector("#t");
    ASSERT_THAT(element, Optional(testing::_));
    auto text = element->cast<SVGTextElement>();
    ASSERT_THAT(text.getComputedTextLength(), testing::DoubleNear(20.0, 1e-6));
    const Vector2d start = ValueOrTestFailure(text.getStartPositionOfChar(0));
    EXPECT_THAT(text.getEndPositionOfChar(0),
                Optional(Vector2Near(start.x + 16.0, start.y + 12.0)));
  }
}

TEST(SVGTextElementPublicApiTests, PathEndpointIncludesAuthoredRotationInBothWritingModes) {
  for (const std::string_view method : {"align", "stretch"}) {
    for (const std::string_view writingMode : {"horizontal-tb", "vertical-rl"}) {
      SCOPED_TRACE(method);
      SCOPED_TRACE(writingMode);
      SVGDocument document = instantiateSubtree(
          std::string("<path id='p' d='M20 20L180 140'/><text id='t' font-size='20' ") +
              "textLength='20' lengthAdjust='spacingAndGlyphs' rotate='90' writing-mode='" +
              std::string(writingMode) + "'><textPath href='#p' method='" + std::string(method) +
              "'>A</textPath></text>",
          kExperimentalOptions);
      auto element = document.querySelector("#t");
      ASSERT_THAT(element, Optional(testing::_));
      auto text = element->cast<SVGTextElement>();
      ASSERT_THAT(text.getComputedTextLength(), testing::DoubleNear(20.0, 1e-6));
      const Vector2d start = ValueOrTestFailure(text.getStartPositionOfChar(0));
      EXPECT_THAT(text.getEndPositionOfChar(0),
                  Optional(Vector2Near(start.x - 12.0, start.y + 16.0)));
    }
  }
}

TEST(SVGTextElementPublicApiTests, VerticalCharacterPositionsStayOnTheTextPosition) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Without baseline properties, the alignment point of the first character is the text position.
  // Each later character starts where the previous one ends, on the same vertical line.
  struct Case {
    std::string_view style;
    double direction = 1.0;  ///< 1 if the line goes down, -1 if it goes up.
  };
  for (const Case& c : {Case{"writing-mode:vertical-rl;text-orientation:upright"},
                        Case{"writing-mode:vertical-lr;text-orientation:upright"},
                        Case{"writing-mode:vertical-rl;text-orientation:mixed"},
                        Case{"writing-mode:vertical-lr;text-orientation:mixed"},
                        Case{"writing-mode:sideways-rl"}, Case{"writing-mode:sideways-lr", -1.0}}) {
    SCOPED_TRACE(c.style);
    SVGDocument document = instantiateSubtree(
        "<text id='t' x='100' y='50' font-size='20' style='" + std::string(c.style) +
        "'>H<tspan style='text-orientation:upright'>H</tspan>H</text>");
    auto element = document.querySelector("#t");
    ASSERT_THAT(element, Optional(testing::_));
    const auto text = element->cast<SVGTextElement>();
    ASSERT_THAT(text.getNumberOfChars(), Eq(3));
    double y = 50.0;
    for (std::size_t index = 0; index < 3; ++index) {
      SCOPED_TRACE(index);
      const double advance = ValueOrTestFailure(text.getSubStringLength(index, 1));
      ASSERT_THAT(advance, testing::Gt(0.0));
      EXPECT_THAT(text.getStartPositionOfChar(index), Optional(Vector2Near(100.0, y)));
      y += c.direction * advance;
      EXPECT_THAT(text.getEndPositionOfChar(index), Optional(Vector2Near(100.0, y)));
    }
  }
}

TEST(SVGTextElementPublicApiTests, UprightPathEndpointIncludesAuthoredRotation) {
  std::ifstream fontFile(
      Runfiles::instance().Rlocation("third_party/resvg-test-suite/fonts/MPLUS1p-Regular.ttf"),
      std::ios::binary);
  ASSERT_THAT(fontFile.good(), testing::IsTrue());
  const auto bytes = std::make_shared<const std::vector<uint8_t>>(
      std::istreambuf_iterator<char>(fontFile), std::istreambuf_iterator<char>());
  ASSERT_THAT(bytes->empty(), testing::IsFalse());
  for (const bool withMark : {false, true}) {
    SCOPED_TRACE(withMark);
    for (const std::string_view method : {"align", "stretch"}) {
      SCOPED_TRACE(method);
      SVGDocument document = instantiateSubtree(
          std::string("<path id='p' d='M20 20L180 140'/><text id='t' font-size='20' ") +
              "font-family='EndpointCjk' textLength='20' lengthAdjust='spacingAndGlyphs' "
              "rotate='90' writing-mode='vertical-rl'><textPath href='#p' method='" +
              std::string(method) + "'>\xe6\x97\xa5" + (withMark ? "&#x301;" : "") +
              "</textPath></text>",
          kExperimentalOptions);
      FontManager manager(document.registry());
      css::FontFace face;
      face.familyName = RcString("EndpointCjk");
      css::FontFaceSource source;
      source.kind = css::FontFaceSource::Kind::Data;
      source.payload = bytes;
      source.trusted = true;
      face.sources.push_back(std::move(source));
      manager.addFontFace(face);
      const FontHandle font = manager.findFont("EndpointCjk");
      ASSERT_THAT(static_cast<bool>(font), testing::IsTrue());
      auto element = document.querySelector("#t");
      ASSERT_THAT(element, Optional(testing::_));
      auto text = element->cast<SVGTextElement>();
      ASSERT_THAT(text.getComputedTextLength(), testing::DoubleNear(20.0, 1e-6));
      const auto* geometry = document.registry().try_get<components::ComputedTextGeometryComponent>(
          element->unsafeEntityHandle().entity());
      ASSERT_THAT(geometry, testing::NotNull());
      const auto run =
          std::find_if(geometry->runs.begin(), geometry->runs.end(),
                       [](const TextRun& value) { return value.onPath && !value.glyphs.empty(); });
      ASSERT_THAT(run, Ne(geometry->runs.end()));
      ASSERT_THAT(run->font, Eq(font));
      ASSERT_THAT(run->glyphs, testing::SizeIs(withMark ? 2 : 1));
      ASSERT_THAT(run->glyphs[0].glyphIndex, testing::Gt(0));
      if (withMark) {
        ASSERT_THAT(run->glyphs[1].glyphIndex, testing::Gt(0));
        ASSERT_THAT(run->glyphs[1].xAdvance, testing::DoubleEq(0.0));
        ASSERT_THAT(run->glyphs[1].yAdvance, testing::DoubleEq(0.0));
        EXPECT_THAT(text.getEndPositionOfChar(1), Eq(text.getEndPositionOfChar(0)));
      }
      EXPECT_THAT(text.getStartPositionOfChar(0), Optional(Vector2Near(20.0, 20.0)));
      EXPECT_THAT(text.getEndPositionOfChar(0), Optional(Vector2Near(8.0, 36.0)));
    }
  }
}

TEST(SVGTextElementPublicApiTests, PathEndpointUsesAdvanceDirectionAcrossAContourCorner) {
  for (const std::string_view method : {"align", "stretch"}) {
    SCOPED_TRACE(method);
    SVGDocument document = instantiateSubtree(
        std::string("<path id='p' d='M0 0H100V100'/><text id='t' font-size='20' ") +
            "textLength='20' lengthAdjust='spacingAndGlyphs'><textPath href='#p' "
            "startOffset='85' method='" +
            std::string(method) + "'>A</textPath></text>",
        kExperimentalOptions);
    auto element = document.querySelector("#t");
    ASSERT_THAT(element, Optional(testing::_));
    auto text = element->cast<SVGTextElement>();
    ASSERT_THAT(text.getComputedTextLength(), testing::DoubleNear(20.0, 1e-6));
    ASSERT_THAT(text.getRotationOfChar(0), Optional(testing::DoubleNear(0.0, 1e-6)));
    const Vector2d start = ValueOrTestFailure(text.getStartPositionOfChar(0));
    EXPECT_THAT(text.getEndPositionOfChar(0), Optional(Vector2Near(start.x + 20.0, start.y)));
  }
}

TEST(SVGTextElementPublicApiTests, FlatEndpointsKeepTheirWritingModeAdvance) {
  for (const std::string_view writingMode : {"horizontal-tb", "vertical-rl"}) {
    SCOPED_TRACE(writingMode);
    SVGDocument document = instantiateSubtree(
        std::string("<text id='t' x='20' y='40' font-size='20' textLength='20' ") +
            "lengthAdjust='spacingAndGlyphs' writing-mode='" + std::string(writingMode) +
            "'>A</text>",
        kExperimentalOptions);
    auto element = document.querySelector("#t");
    ASSERT_THAT(element, Optional(testing::_));
    auto text = element->cast<SVGTextElement>();
    ASSERT_THAT(text.getComputedTextLength(), testing::DoubleNear(20.0, 1e-6));
    const Vector2d start = ValueOrTestFailure(text.getStartPositionOfChar(0));
    const Vector2d expected = writingMode == "horizontal-tb" ? Vector2d(start.x + 20.0, start.y)
                                                             : Vector2d(start.x, start.y + 20.0);
    EXPECT_THAT(text.getEndPositionOfChar(0), Optional(Vector2Near(expected.x, expected.y)));
  }
}

TEST(SVGTextElementPublicApiTests, TextGeometryApisReturnComputedValues) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABC</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  ASSERT_EQ(textElement.getNumberOfChars(), 3);
  EXPECT_NEAR(textElement.getComputedTextLength(), 25.0, 0.05);
  EXPECT_THAT(textElement.getSubStringLength(0, 2),
              testing::Optional(testing::DoubleNear(16.66, 0.05)));

  const Vector2d start = ValueOrTestFailure(textElement.getStartPositionOfChar(0));
  EXPECT_NEAR(start.x, 10.0, 0.5);
  EXPECT_NEAR(start.y, 20.0, 0.5);
  const Vector2d end = ValueOrTestFailure(textElement.getEndPositionOfChar(0));
  EXPECT_GE(end.x, start.x);
  EXPECT_NEAR(end.y, start.y, 1.0);

  const Box2d extent = ValueOrTestFailure(textElement.getExtentOfChar(0));
  EXPECT_THAT(extent, BoxEq(Vector2Near(10.4531, 11.3281), Vector2Near(18.125, 20.0)));
  EXPECT_EQ(textElement.getCharNumAtPosition((extent.topLeft + extent.bottomRight) * 0.5), 0);

  const std::vector<Path> paths = textElement.convertToPath();
  EXPECT_FALSE(paths.empty());
  // Both text tiers scale the font's unrounded advances and outlines to the requested size.
  const Box2d inkBounds = textElement.inkBoundingBox();
  EXPECT_THAT(inkBounds, BoxEq(Vector2Near(10.45, 11.204), Vector2Near(34.36, 20.12)));

  const Box2d objectBounds = textElement.objectBoundingBox();
  EXPECT_THAT(objectBounds, BoxEq(Vector2Near(10.0, 8.6), Vector2Near(34.984, 22.7)));
}

TEST(SVGTextElementPublicApiTests, AppendTextAndAdvanceTextChunkUpdateTextContent) {
  SVGDocument document;
  SVGTextElement text = SVGTextElement::Create(document);

  EXPECT_EQ(text.textContent(), "");
  text.advanceTextChunk();
  text.appendText("Hello");
  EXPECT_EQ(text.textContent(), "Hello");
  text.advanceTextChunk();
  text.appendText("World");
  EXPECT_EQ(text.textContent(), "HelloWorld");
}

TEST(SVGTextElementPublicApiTests, DetachedElementMutatorsDoNotRequireTree) {
  SVGDocument document;
  SVGTextElement text = SVGTextElement::Create(document);

  text.setTextLength(Lengthd(10.0, Lengthd::Unit::Px));
  text.setLengthAdjust(LengthAdjust::SpacingAndGlyphs);

  EXPECT_THAT(text.textLength(), Optional(LengthIs(10.0, Lengthd::Unit::Px)));
  EXPECT_EQ(text.lengthAdjust(), LengthAdjust::SpacingAndGlyphs);
}

TEST(SVGTextElementPublicApiTests, TspanMutatorsHandleMissingTreeComponent) {
  SVGDocument document;
  SVGTSpanElement text = SVGTSpanElement::Create(document);
  text.entityHandle().remove<::donner::components::TreeComponent>();

  text.setTextLength(Lengthd(12.0, Lengthd::Unit::Px));
  text.setLengthAdjust(LengthAdjust::SpacingAndGlyphs);

  EXPECT_THAT(text.textLength(), Optional(LengthIs(12.0, Lengthd::Unit::Px)));
  EXPECT_EQ(text.lengthAdjust(), LengthAdjust::SpacingAndGlyphs);
}

TEST(SVGTextElementPublicApiTests, EndPositionOfCharReturnsComputedValue) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABC</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();
  const Vector2d start = ValueOrTestFailure(textElement.getStartPositionOfChar(0));
  const Vector2d end = ValueOrTestFailure(textElement.getEndPositionOfChar(0));
  EXPECT_GT(end.x, start.x);
  EXPECT_NEAR(end.y, start.y, 1.0);
}

TEST(SVGTextElementPublicApiTests, SizeAdjustCharacterGeometryMatchesExplicitFontSize) {
  SVGDocument document = instantiateSubtree(R"(
    <svg viewBox="0 0 200 200" font-family="MetricNotoSans">
      <text id="small" y="100" font-size="64" font-size-adjust="0.3">Text</text>
      <text id="small-control" y="100" font-size="35.82089552238806">Text</text>
      <text id="large" y="100" font-size="64" font-size-adjust="0.6">Text</text>
      <text id="large-control" y="100" font-size="71.64179104477612">Text</text>
    </svg>
  )",
                                            {}, Vector2i(500, 500));

  const std::string fontPath =
      Runfiles::instance().Rlocation("third_party/resvg-test-suite/fonts/NotoSans-Regular.ttf");
  std::ifstream fontFile(fontPath, std::ios::binary);
  ASSERT_THAT(fontFile.good(), testing::IsTrue()) << "Cannot read the pinned Noto Sans fixture";
  const auto bytes = std::make_shared<const std::vector<uint8_t>>(
      std::istreambuf_iterator<char>(fontFile), std::istreambuf_iterator<char>());
  ASSERT_THAT(*bytes, testing::Not(testing::IsEmpty()));
  css::FontFaceSource source;
  source.kind = css::FontFaceSource::Kind::Data;
  source.payload = bytes;
  source.trusted = true;
  css::FontFace face;
  face.familyName = RcString("MetricNotoSans");
  face.fontWeight = 400;
  face.sources.push_back(std::move(source));
  FontManager fontManager(document.registry());
  fontManager.addFontFace(face);
  const FontHandle font = fontManager.findFont("MetricNotoSans");
  ASSERT_THAT(fontManager.fontData(font), BytesEqual(*bytes));
  RecordProperty("font_fixture", "NotoSans-Regular.ttf");
  RecordProperty("font_units_per_em", 1000);
  RecordProperty("font_x_height", 536);

  // Each control uses 64 * adjustment / (536 / 1000), independent of backend metric quantization.
  for (const auto& [adjustedId, controlId] :
       {std::pair{"#small", "#small-control"}, std::pair{"#large", "#large-control"}}) {
    SCOPED_TRACE(adjustedId);
    const auto adjusted = document.querySelector(adjustedId)->cast<SVGTextElement>();
    const auto control = document.querySelector(controlId)->cast<SVGTextElement>();
    EXPECT_THAT(adjusted.getComputedTextLength(), testing::Gt(0.0));
    EXPECT_THAT(adjusted.getComputedTextLength(),
                testing::DoubleNear(control.getComputedTextLength(), 1e-4));
    for (size_t i = 0; i < 4; ++i) {
      SCOPED_TRACE(i);
      const Vector2d expectedSize = ValueOrTestFailure(control.getExtentOfChar(i)).size();
      EXPECT_THAT(ValueOrTestFailure(adjusted.getExtentOfChar(i)).size(),
                  Vector2Eq(testing::DoubleNear(expectedSize.x, 1e-4),
                            testing::DoubleNear(expectedSize.y, 1e-4)));
    }
    const auto& runs =
        document.registry()
            .get<components::ComputedTextGeometryComponent>(adjusted.unsafeEntityHandle().entity())
            .runs;
    const auto glyphRun = std::find_if(runs.begin(), runs.end(),
                                       [](const TextRun& run) { return !run.glyphs.empty(); });
    ASSERT_THAT(glyphRun != runs.end(), testing::IsTrue());
    EXPECT_THAT(glyphRun->font, testing::Eq(font));
    RecordProperty(std::string(adjustedId + 1) + "_used_size_px",
                   std::to_string(glyphRun->usedFontSizePx));
  }
}

TEST(SVGTextElementPublicApiTests, SpanLengthsUseTheSpansMeasuredLineMetrics) {
  SVGDocument document = instantiateSubtree(R"(
    <svg viewBox="0 0 300 200" font-family="MetricNotoSans">
      <text x="10" y="20" font-size="20" style="line-height:30px">A<tspan id="local"
        font-size="25" style="line-height:2;letter-spacing:.2lh" dy="1lh">BC</tspan></text>
      <text x="10" y="20" font-size="20">A<tspan id="control" font-size="25"
        letter-spacing="10px" dy="50px">BC</tspan></text>
      <text x="150" y="100" font-size="20"><tspan id="shift-local" font-size="25"
        style="line-height:2;baseline-shift:1lh">D</tspan></text>
      <text x="150" y="100" font-size="20"><tspan id="shift-control" font-size="25"
        baseline-shift="50px">D</tspan></text>
      <text x="10" y="150" font-size="20"><tspan id="length-local" font-size="25"
        style="line-height:2" textLength="2lh" lengthAdjust="spacingAndGlyphs"><tspan
        id="length-descendant">EF</tspan></tspan></text>
      <text x="10" y="150" font-size="20"><tspan id="length-control" font-size="25"
        textLength="100px" lengthAdjust="spacingAndGlyphs"><tspan>EF</tspan></tspan></text>
      <text x="210" y="40" font-size="20"><tspan id="normal-local" font-size="25"
        dy="1lh">G</tspan></text>
      <text x="210" y="40" font-size="20"><tspan id="normal-control" font-size="25"
        dy="34.05px">G</tspan></text>
      <text x="210" y="100" font-size="20"><tspan id="ex-local" font-size="25"
        style="line-height:2ex" dy="1lh">H</tspan></text>
      <text x="210" y="100" font-size="20"><tspan id="ex-control" font-size="25"
        dy="26.8px">H</tspan></text>
      <text x="1em" y="1em" font-size="20"><tspan id="ancestor-position-local"
        font-size="40" dx="1em" dy="1em">I</tspan></text>
      <text x="20px" y="20px" font-size="20"><tspan id="ancestor-position-control"
        font-size="40" dx="40px" dy="40px">I</tspan></text>
      <path id="position-track" d="M0 190H300"/>
      <text x="1em" font-size="20"><textPath href="#position-track"><tspan
        id="path-position-local" font-size="40" dx="1em">J</tspan></textPath></text>
      <text x="20px" font-size="20"><textPath href="#position-track"><tspan
        id="path-position-control" font-size="40" dx="40px">J</tspan></textPath></text>
    </svg>
  )",
                                            {}, Vector2i(300, 200));

  const std::string fontPath =
      Runfiles::instance().Rlocation("third_party/resvg-test-suite/fonts/NotoSans-Regular.ttf");
  std::ifstream fontFile(fontPath, std::ios::binary);
  ASSERT_THAT(fontFile.good(), testing::IsTrue()) << "Cannot read the pinned Noto Sans fixture";
  const auto bytes = std::make_shared<const std::vector<uint8_t>>(
      std::istreambuf_iterator<char>(fontFile), std::istreambuf_iterator<char>());
  css::FontFaceSource source;
  source.kind = css::FontFaceSource::Kind::Data;
  source.payload = bytes;
  source.trusted = true;
  css::FontFace face;
  face.familyName = RcString("MetricNotoSans");
  face.fontWeight = 400;
  face.sources.push_back(std::move(source));
  FontManager fontManager(document.registry());
  fontManager.addFontFace(face);
  ASSERT_THAT(fontManager.fontData(fontManager.findFont("MetricNotoSans")), BytesEqual(*bytes));

  const auto local = document.querySelector("#local")->cast<SVGTSpanElement>();
  const auto control = document.querySelector("#control")->cast<SVGTSpanElement>();
  for (size_t index = 0; index < 2; ++index) {
    EXPECT_THAT(local.getStartPositionOfChar(index),
                Optional(Vector2Near(ValueOrTestFailure(control.getStartPositionOfChar(index)).x,
                                     ValueOrTestFailure(control.getStartPositionOfChar(index)).y)));
  }
  const auto shiftLocal = document.querySelector("#shift-local")->cast<SVGTSpanElement>();
  const auto shiftControl = document.querySelector("#shift-control")->cast<SVGTSpanElement>();
  EXPECT_THAT(shiftLocal.getStartPositionOfChar(0),
              Optional(Vector2Near(ValueOrTestFailure(shiftControl.getStartPositionOfChar(0)).x,
                                   ValueOrTestFailure(shiftControl.getStartPositionOfChar(0)).y)));
  const auto lengthLocal = document.querySelector("#length-local")->cast<SVGTSpanElement>();
  const auto lengthControl = document.querySelector("#length-control")->cast<SVGTSpanElement>();
  const auto lengthDescendant =
      document.querySelector("#length-descendant")->cast<SVGTSpanElement>();
  ASSERT_EQ(lengthDescendant.getNumberOfChars(), 2);
  EXPECT_THAT(lengthLocal.getComputedTextLength(), testing::DoubleNear(100.0, 1e-6));
  EXPECT_THAT(lengthLocal.getComputedTextLength(),
              testing::DoubleNear(lengthControl.getComputedTextLength(), 1e-6));
  for (size_t index = 0; index < 2; ++index) {
    EXPECT_THAT(
        lengthLocal.getStartPositionOfChar(index),
        Optional(Vector2Near(ValueOrTestFailure(lengthControl.getStartPositionOfChar(index)).x,
                             ValueOrTestFailure(lengthControl.getStartPositionOfChar(index)).y)));
  }
  for (const auto& [localId, controlId] :
       {std::pair{"#normal-local", "#normal-control"}, std::pair{"#ex-local", "#ex-control"}}) {
    const auto measured = document.querySelector(localId)->cast<SVGTSpanElement>();
    const auto explicitPixels = document.querySelector(controlId)->cast<SVGTSpanElement>();
    EXPECT_THAT(
        measured.getStartPositionOfChar(0),
        Optional(Vector2Near(ValueOrTestFailure(explicitPixels.getStartPositionOfChar(0)).x,
                             ValueOrTestFailure(explicitPixels.getStartPositionOfChar(0)).y)));
  }
  const auto ancestorLocal =
      document.querySelector("#ancestor-position-local")->cast<SVGTSpanElement>();
  const auto ancestorControl =
      document.querySelector("#ancestor-position-control")->cast<SVGTSpanElement>();
  EXPECT_THAT(
      ancestorLocal.getStartPositionOfChar(0),
      Optional(Vector2Near(ValueOrTestFailure(ancestorControl.getStartPositionOfChar(0)).x,
                           ValueOrTestFailure(ancestorControl.getStartPositionOfChar(0)).y)));
  const auto pathLocal = document.querySelector("#path-position-local")->cast<SVGTSpanElement>();
  const auto pathControl =
      document.querySelector("#path-position-control")->cast<SVGTSpanElement>();
  EXPECT_THAT(pathLocal.getStartPositionOfChar(0),
              Optional(Vector2Near(ValueOrTestFailure(pathControl.getStartPositionOfChar(0)).x,
                                   ValueOrTestFailure(pathControl.getStartPositionOfChar(0)).y)));
}

// CSS Inline Layout 3, 5.1: a number multiplies the font size, a percentage is relative to it, and
// a length is used as is. Each value here is 40px, unlike the font's own line spacing.
TEST(SVGTextElementPublicApiTests, LineHeightValuesSetTheSpacingOfWrappedLines) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view lineHeight : {"2", "40px", "200%"}) {
    SCOPED_TRACE(lineHeight);
    SVGDocument document = instantiateSubtree(
        std::string(
            R"svg(<text x="10" y="20" font-size="20" inline-size="40" style="line-height:)svg") +
        std::string(lineHeight) +
        R"svg("><tspan id="first">aaa</tspan> <tspan id="second">bbb</tspan> <tspan
        id="third">ccc</tspan></text>)svg");
    const auto baseline = [&](std::string_view selector) {
      return ValueOrTestFailure(
                 document.querySelector(selector)->cast<SVGTSpanElement>().getStartPositionOfChar(
                     0))
          .y;
    };
    EXPECT_THAT(baseline("#second") - baseline("#first"), testing::DoubleNear(40.0, 1e-4));
    EXPECT_THAT(baseline("#third") - baseline("#second"), testing::DoubleNear(40.0, 1e-4));
  }
}

TEST(SVGTextElementPublicApiTests, CalculatedBaselineShiftUsesDeclaringFontForPercentages) {
  SVGDocument document = instantiateSubtree(R"svg(
    <svg width="300" height="200" viewBox="0 0 300 200">
      <text x="20" y="120" font-size="20"><tspan id="local"
        baseline-shift="calc(50% + 0px)">A</tspan></text>
      <text x="20" y="120" font-size="20"><tspan id="literal" baseline-shift="50%">A</tspan></text>
      <text x="20" y="120" font-size="20"><tspan baseline-shift="calc(50% + 10vh)">
        <tspan id="nested" font-size="40" baseline-shift="calc(25% + 2px)">A</tspan></tspan></text>
      <text x="20" y="120" font-size="20"><tspan baseline-shift="30px">
        <tspan id="pixels" font-size="40" baseline-shift="12px">A</tspan></tspan></text>
    </svg>)svg",
                                            {}, Vector2i(300, 200));
  const auto position = [&](std::string_view selector) {
    return ValueOrTestFailure(
        document.querySelector(selector)->cast<SVGTSpanElement>().getStartPositionOfChar(0));
  };
  const Vector2d literal = position("#literal");
  const Vector2d pixels = position("#pixels");
  EXPECT_THAT(position("#local"), Vector2Near(literal.x, literal.y));
  EXPECT_THAT(position("#nested"), Vector2Near(pixels.x, pixels.y));
}

TEST(SVGTextElementPublicApiTests, SpanCanDisableInheritedSizeAdjustment) {
  SVGDocument document = instantiateSubtree(R"(
    <svg viewBox="0 0 200 200" font-size="64">
      <text font-size-adjust="0.3"><tspan id="reset" font-size-adjust="none">Text</tspan></text>
      <text id="control">Text</text>
    </svg>
  )");
  const auto reset = document.querySelector("#reset")->cast<SVGTSpanElement>();
  const auto control = document.querySelector("#control")->cast<SVGTextElement>();
  EXPECT_THAT(reset.getComputedTextLength(),
              testing::DoubleNear(control.getComputedTextLength(), 1e-4));
  EXPECT_THAT(ValueOrTestFailure(reset.getExtentOfChar(0)).size(),
              Vector2Near(ValueOrTestFailure(control.getExtentOfChar(0)).size().x,
                          ValueOrTestFailure(control.getExtentOfChar(0)).size().y));
}

TEST(SVGTextElementPublicApiTests, SelectSubstringIsNoOp) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABC</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();
  const double before = textElement.getComputedTextLength();
  EXPECT_THAT(textElement.selectSubString(0, 2), Succeeds());
  const double after = textElement.getComputedTextLength();
  EXPECT_DOUBLE_EQ(before, after);
}

TEST(SVGTextElementPublicApiTests, ZeroAdjustedSizePreservesAddressableCharacters) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="root" x="10" y="20" font-size="20" font-size-adjust="0">A<tspan id="span">BC</tspan></text>
    </svg>
  )-",
                                       kExperimentalOptions);
  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  auto span = doc.querySelector("#span")->cast<SVGTSpanElement>();
  ASSERT_EQ(root.getNumberOfChars(), 3);
  ASSERT_EQ(span.getNumberOfChars(), 2);
  EXPECT_DOUBLE_EQ(root.getComputedTextLength(), 0.0);
  EXPECT_THAT(root.getSubStringLength(1, 2), testing::Optional(testing::DoubleEq(0.0)));
  EXPECT_THAT(root.convertToPath(), testing::IsEmpty());
  EXPECT_THAT(root.inkBoundingBox().isEmpty(), testing::IsTrue());
  for (long index = 0; index < 3; ++index) {
    EXPECT_EQ(root.getStartPositionOfChar(index), Vector2d(10, 20));
    EXPECT_EQ(root.getEndPositionOfChar(index), Vector2d(10, 20));
    EXPECT_EQ(ValueOrTestFailure(root.getExtentOfChar(index)).size(), Vector2d::Zero());
  }
  EXPECT_EQ(span.getStartPositionOfChar(0), root.getStartPositionOfChar(1));
}

TEST(SVGTextElementPublicApiTests, ZeroAdjustedSizeFollowsAnchoringAndLengthAdjustment) {
  for (const std::string& length :
       {std::string(), std::string("textLength='40' lengthAdjust='spacingAndGlyphs'")}) {
    SCOPED_TRACE(length);
    SVGDocument doc = instantiateSubtree(
        "<svg viewBox='0 0 120 40'><text id='root' x='80' y='20' text-anchor='end' font-size='20'>"
        "<tspan " +
            length + ">A</tspan><tspan font-size-adjust='0'>B</tspan></text></svg>",
        kExperimentalOptions);
    auto root = doc.querySelector("#root")->cast<SVGTextElement>();
    ASSERT_EQ(root.getNumberOfChars(), 2);
    EXPECT_THAT(
        root.getEndPositionOfChar(0),
        testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(80.0, 1e-6))));
    EXPECT_EQ(root.getStartPositionOfChar(1), root.getEndPositionOfChar(0));
    EXPECT_EQ(root.getEndPositionOfChar(1), root.getEndPositionOfChar(0));
  }
}

TEST(SVGTextElementPublicApiTests, ZeroAdjustedSizeConsumesPositionListsWithoutInk) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="root" x="10 30 60" y="20" dx="0 2 3" font-size="20" font-size-adjust="0">ABC</text>
    </svg>
  )-",
                                       kExperimentalOptions);
  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  ASSERT_EQ(root.getNumberOfChars(), 3);
  EXPECT_EQ(root.getStartPositionOfChar(0), Vector2d(10, 20));
  EXPECT_EQ(root.getStartPositionOfChar(1), Vector2d(32, 20));
  EXPECT_EQ(root.getStartPositionOfChar(2), Vector2d(63, 20));
  EXPECT_THAT(root.convertToPath(), testing::IsEmpty());
  EXPECT_THAT(root.inkBoundingBox().isEmpty(), testing::IsTrue());
}

TEST(SVGTextElementPublicApiTests, TspanApisFilterToOwnSubtree) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="root" x="10" y="20" font-family="fallback-font" font-size="12px">
        A<tspan id="span" dx="6" rotate="30">BC</tspan>
      </text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  auto span = doc.querySelector("#span")->cast<SVGTSpanElement>();

  ASSERT_EQ(root.getNumberOfChars(), 3);
  ASSERT_EQ(span.getNumberOfChars(), 2);
  EXPECT_NEAR(span.getComputedTextLength(), ValueOrTestFailure(root.getSubStringLength(1, 2)),
              1e-6);
  EXPECT_EQ(span.getExtentOfChar(0), root.getExtentOfChar(1));
  EXPECT_THAT(span.getRotationOfChar(0), testing::Optional(testing::DoubleEq(30.0)));
  EXPECT_EQ(span.getStartPositionOfChar(0), root.getStartPositionOfChar(1));
}

// An index at or past getNumberOfChars() is the spec's IndexSizeError.
TEST(SVGTextElementPublicApiTests, OutOfRangeCharacterIndexIsAnIndexSizeError) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="root" x="10" y="20" font-size="12px">AB<tspan id="span" rotate="30">CD</tspan></text>
      <text id="empty" x="10" y="30"></text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  auto span = doc.querySelector("#span")->cast<SVGTSpanElement>();
  auto empty = doc.querySelector("#empty")->cast<SVGTextElement>();
  ASSERT_EQ(root.getNumberOfChars(), 4);
  ASSERT_EQ(span.getNumberOfChars(), 2);
  ASSERT_EQ(empty.getNumberOfChars(), 0);

  constexpr std::size_t kHuge = std::numeric_limits<std::size_t>::max();
  for (const std::size_t index : {std::size_t{4}, std::size_t{5}, kHuge}) {
    SCOPED_TRACE(testing::Message() << "root index " << index);
    EXPECT_THAT(root.getStartPositionOfChar(index), IsDomError(DomErrorType::IndexSizeError));
    EXPECT_THAT(root.getEndPositionOfChar(index), IsDomError(DomErrorType::IndexSizeError));
    EXPECT_THAT(root.getExtentOfChar(index), IsDomError(DomErrorType::IndexSizeError));
    EXPECT_THAT(root.getRotationOfChar(index), IsDomError(DomErrorType::IndexSizeError));
    EXPECT_THAT(root.getSubStringLength(index, 0), IsDomError(DomErrorType::IndexSizeError));
    EXPECT_THAT(root.getSubStringLength(index, 1), IsDomError(DomErrorType::IndexSizeError));
  }

  // Indices on a tspan count from its own first character, so its range ends before the root's.
  EXPECT_THAT(root.getStartPositionOfChar(3), HoldsValue(testing::_));
  EXPECT_THAT(span.getStartPositionOfChar(1), Optional(Eq(root.getStartPositionOfChar(3))));
  EXPECT_THAT(span.getRotationOfChar(1), Optional(testing::DoubleEq(30.0)));
  EXPECT_THAT(span.getStartPositionOfChar(2), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(span.getEndPositionOfChar(2), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(span.getExtentOfChar(2), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(span.getRotationOfChar(2), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(span.getSubStringLength(2, 1), IsDomError(DomErrorType::IndexSizeError));

  // An element without addressable characters has no valid index, not even 0.
  EXPECT_THAT(empty.getStartPositionOfChar(0), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(empty.getEndPositionOfChar(0), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(empty.getExtentOfChar(0), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(empty.getRotationOfChar(0), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(empty.getSubStringLength(0, 0), IsDomError(DomErrorType::IndexSizeError));
}

/// Where a text content element is that is not inside a `<text>`.
enum class PlaceOutsideText { WithoutParent, BelowSvg, TakenOut };

/// The parameters are the name of an element and its place.
class TextContentOutsideTextTest
    : public testing::TestWithParam<std::tuple<const char*, PlaceOutsideText>> {
protected:
  void SetUp() override {
    const auto& [name, place] = GetParam();
    const auto find = [&](std::string_view parent) {
      return document_.querySelector(std::string(parent) + " > " + name);
    };
    if (place == PlaceOutsideText::WithoutParent) {
      Expected<SVGElement, DomError> created = SVGElement::CreateElement(document_, name);
      ASSERT_THAT(created, Succeeds());
      EXPECT_THAT(created->setTextContent("AB"), Succeeds());
      element_ = *created;
    } else {
      element_ = find(place == PlaceOutsideText::BelowSvg ? "svg" : "text");
    }
    ASSERT_THAT(element_, Ne(std::nullopt));
    if (place == PlaceOutsideText::TakenOut) {
      ASSERT_THAT(content().getNumberOfChars(), Eq(2));
      element_->remove();
    }
  }

  SVGTextContentElement content() const { return element_->cast<SVGTextContentElement>(); }

  SVGDocument document_ = instantiateSubtree(R"-(
    <path id="line" d="M 0 20 H 100"/>
    <tspan>AB</tspan><textPath href="#line">AB</textPath><a>AB</a>
    <text x="10" y="20"><tspan>AB</tspan><textPath href="#line">AB</textPath><a>AB</a></text>
  )-");
  std::optional<SVGElement> element_;
};

// SPEC: SVG 2, section 11.10.1: only characters that take part in the layout of a text can be
// addressed.
TEST_P(TextContentOutsideTextTest, HasNoCharacters) {
  SVGTextContentElement element = content();
  EXPECT_THAT(element.getNumberOfChars(), Eq(0));
  EXPECT_THAT(element.getComputedTextLength(), Eq(0.0));
  EXPECT_THAT(element.getCharNumAtPosition(Vector2d(11, 18)), Eq(-1));
  EXPECT_THAT(element.getBBox(), Eq(Box2d()));

  const auto isIndexError = IsDomError(DomErrorType::IndexSizeError);
  EXPECT_THAT(element.getStartPositionOfChar(0), isIndexError);
  EXPECT_THAT(element.getEndPositionOfChar(0), isIndexError);
  EXPECT_THAT(element.getExtentOfChar(0), isIndexError);
  EXPECT_THAT(element.getRotationOfChar(0), isIndexError);
  EXPECT_THAT(element.getSubStringLength(0, 1), isIndexError);
  EXPECT_THAT(element.selectSubString(0, 0), isIndexError);
}

TEST_P(TextContentOutsideTextTest, HasCharactersAgainInsideAText) {
  SVGTextContentElement element = content();
  EXPECT_THAT(element.getNumberOfChars(), Eq(0));
  if (std::get<0>(GetParam()) == std::string_view("textPath")) {
    element.setAttribute("href", "#line");
  }
  EXPECT_THAT(document_.querySelector("text")->appendChild(element), Succeeds());
  EXPECT_THAT(element.getNumberOfChars(), Eq(2));
  EXPECT_THAT(element.getStartPositionOfChar(1), HoldsValue(testing::_));
}

std::string PlaceOutsideTextName(
    const testing::TestParamInfo<TextContentOutsideTextTest::ParamType>& info) {
  constexpr std::array kPlaceNames = {"WithoutParent", "BelowSvg", "TakenOut"};
  const auto& [name, place] = info.param;
  return std::string(name) + "_" + kPlaceNames[static_cast<std::size_t>(place)];
}

INSTANTIATE_TEST_SUITE_P(SVGTextElement, TextContentOutsideTextTest,
                         testing::Combine(testing::Values("tspan", "textPath", "a"),
                                          testing::Values(PlaceOutsideText::WithoutParent,
                                                          PlaceOutsideText::BelowSvg,
                                                          PlaceOutsideText::TakenOut)),
                         PlaceOutsideTextName);

// getSubStringLength clamps a range that runs past the last character instead of failing.
TEST(SVGTextElementPublicApiTests, SubStringLengthClampsRangePastTheEnd) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="root" x="10" y="20" font-size="12px">ABCD</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  ASSERT_EQ(root.getNumberOfChars(), 4);
  const double total = root.getComputedTextLength();
  ASSERT_THAT(total, testing::Gt(0.0));
  const Expected<double, DomError> last = root.getSubStringLength(3, 1);
  ASSERT_THAT(last, Optional(testing::Gt(0.0)));

  constexpr std::size_t kHuge = std::numeric_limits<std::size_t>::max();
  EXPECT_THAT(root.getSubStringLength(0, kHuge), Optional(testing::DoubleNear(total, 1e-9)));
  EXPECT_THAT(root.getSubStringLength(3, 2), Optional(testing::DoubleNear(*last, 1e-9)));
  EXPECT_THAT(root.getSubStringLength(3, kHuge), Optional(testing::DoubleNear(*last, 1e-9)));
  EXPECT_THAT(root.getSubStringLength(3, kHuge - 2), Optional(testing::DoubleNear(*last, 1e-9)));
  EXPECT_THAT(root.getSubStringLength(3, 0), Optional(testing::DoubleEq(0.0)));
}

// DOM text methods index UTF-16 code units: a supplementary code point is two characters and a
// combining mark is its own character. Units that belong to one typographic character report its
// geometry, and only the first of them carries its advance.
TEST(SVGTextElementPublicApiTests, CharacterIndicesCountUtf16CodeUnits) {
  // The rotate list is indexed by code point instead, so the b takes its sixth value.
  // Root units: a=0, U+1F600=1,2, e=3, U+0301=4; tspan units: U+1F600=5,6, b=7.
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="root" x="10" y="20" font-size="12px" rotate="10 20 30 40 50 60">a&#x1F600;e&#x301;<tspan id="span">&#x1F600;b</tspan></text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  auto span = doc.querySelector("#span")->cast<SVGTSpanElement>();
  ASSERT_EQ(root.getNumberOfChars(), 8);
  ASSERT_EQ(span.getNumberOfChars(), 3);

  const auto expectSameTypographicCharacter = [&root](std::size_t first, std::size_t alias) {
    SCOPED_TRACE(testing::Message() << "units " << first << " and " << alias);
    ASSERT_THAT(root.getStartPositionOfChar(first), HoldsValue(testing::_));
    EXPECT_THAT(root.getStartPositionOfChar(alias), Eq(root.getStartPositionOfChar(first)));
    EXPECT_THAT(root.getEndPositionOfChar(alias), Eq(root.getEndPositionOfChar(first)));
    EXPECT_THAT(root.getExtentOfChar(alias), Eq(root.getExtentOfChar(first)));
    EXPECT_THAT(root.getRotationOfChar(alias), Eq(root.getRotationOfChar(first)));
    ASSERT_THAT(root.getSubStringLength(first, 1), Optional(testing::Gt(0.0)));
    EXPECT_THAT(root.getSubStringLength(alias, 1), Optional(testing::DoubleEq(0.0)));
    EXPECT_THAT(root.getSubStringLength(first, 2),
                Optional(testing::DoubleEq(ValueOrTestFailure(root.getSubStringLength(first, 1)))));
  };
  expectSameTypographicCharacter(1, 2);  // Surrogate pair.
  expectSameTypographicCharacter(3, 4);  // Base letter and combining acute.
  expectSameTypographicCharacter(5, 6);  // Surrogate pair inside the tspan.

  EXPECT_THAT(root.getRotationOfChar(0), Optional(testing::DoubleEq(10.0)));
  EXPECT_THAT(root.getRotationOfChar(2), Optional(testing::DoubleEq(20.0)));
  EXPECT_THAT(root.getRotationOfChar(4), Optional(testing::DoubleEq(30.0)));
  EXPECT_THAT(root.getRotationOfChar(6), Optional(testing::DoubleEq(50.0)));
  EXPECT_THAT(root.getRotationOfChar(7), Optional(testing::DoubleEq(60.0)));

  // The unit after each sequence starts a new typographic character.
  EXPECT_THAT(root.getStartPositionOfChar(3), Ne(root.getStartPositionOfChar(1)));
  EXPECT_THAT(root.getStartPositionOfChar(5), Ne(root.getStartPositionOfChar(3)));
  EXPECT_THAT(root.getStartPositionOfChar(7), Ne(root.getStartPositionOfChar(5)));

  // The tspan's indices are the root's, shifted to the tspan's first unit.
  for (std::size_t index = 0; index < 3; ++index) {
    SCOPED_TRACE(testing::Message() << "span index " << index);
    EXPECT_THAT(span.getStartPositionOfChar(index), Eq(root.getStartPositionOfChar(index + 5)));
    EXPECT_THAT(span.getEndPositionOfChar(index), Eq(root.getEndPositionOfChar(index + 5)));
    EXPECT_THAT(span.getExtentOfChar(index), Eq(root.getExtentOfChar(index + 5)));
  }
  EXPECT_THAT(
      span.getSubStringLength(0, 3),
      Optional(testing::DoubleNear(ValueOrTestFailure(root.getSubStringLength(5, 3)), 1e-9)));
  EXPECT_THAT(root.getSubStringLength(0, 8),
              Optional(testing::DoubleNear(root.getComputedTextLength(), 1e-9)));
  EXPECT_THAT(span.getStartPositionOfChar(3), IsDomError(DomErrorType::IndexSizeError));
  EXPECT_THAT(root.getStartPositionOfChar(8), IsDomError(DomErrorType::IndexSizeError));
}

// ── Cache invalidation tests ────────────────────────────────────────────────

TEST(SVGTextElementCacheTests, GeometryIsCachedAcrossQueries) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 120 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABC</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  // First query populates cache.
  const double len1 = textElement.getComputedTextLength();
  // Second query should return same result from cache.
  const double len2 = textElement.getComputedTextLength();
  EXPECT_DOUBLE_EQ(len1, len2);
}

TEST(SVGTextElementCacheTests, SetTextLengthInvalidatesCache) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABCDEF</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  // textLength affects glyph positions, so use start position of last char.
  const Vector2d posBefore = ValueOrTestFailure(textElement.getStartPositionOfChar(5));

  // Setting textLength should invalidate the cache and change glyph positions.
  textElement.setTextLength(Lengthd(200.0, Lengthd::Unit::Px));
  const Vector2d posAfter = ValueOrTestFailure(textElement.getStartPositionOfChar(5));
  // The last character should have moved significantly.
  EXPECT_GT(std::abs(posAfter.x - posBefore.x), 10.0);
}

// With the default `lengthAdjust="spacing"`, the per-gap adjustment also accrues after the span's
// last character. SVG 2 does not define how following text moves; Chrome shifts it by the accrued
// amount, and the resvg references agree.
TEST(SVGTextElementPublicApiTests, TSpanTextLengthAdvancesFollowingText) {
  const auto layout = [](std::string_view spanAttributes) {
    return instantiateSubtree(std::string(R"(
    <svg viewBox="0 0 200 40">
      <text id="root" x="20" y="20" font-family="fallback-font" font-size="12px">Some<tspan
        id="span" )") + std::string(spanAttributes) +
                              R"(>long</tspan>text</text>
    </svg>
  )");
  };
  SVGDocument natural = layout("");
  SVGDocument adjusted = layout(R"(textLength="80")");

  auto naturalRoot = natural.querySelector("#root")->cast<SVGTextElement>();
  auto naturalSpan = natural.querySelector("#span")->cast<SVGTSpanElement>();
  auto root = adjusted.querySelector("#root")->cast<SVGTextElement>();
  auto span = adjusted.querySelector("#span")->cast<SVGTSpanElement>();
  const double adjustedStart = ValueOrTestFailure(span.getStartPositionOfChar(0)).x;
  const double adjustedEnd = ValueOrTestFailure(span.getEndPositionOfChar(3)).x;
  const double gapAdjustment =
      (ValueOrTestFailure(span.getStartPositionOfChar(1)).x - adjustedStart) -
      (ValueOrTestFailure(naturalSpan.getStartPositionOfChar(1)).x -
       ValueOrTestFailure(naturalSpan.getStartPositionOfChar(0)).x);
  const double naturalFollowingGap = ValueOrTestFailure(naturalRoot.getStartPositionOfChar(8)).x -
                                     ValueOrTestFailure(naturalSpan.getEndPositionOfChar(3)).x;

  EXPECT_NEAR(adjustedEnd - adjustedStart, 80.0, 0.5);
  EXPECT_THAT(gapAdjustment, testing::Gt(1.0));
  EXPECT_NEAR(ValueOrTestFailure(root.getStartPositionOfChar(8)).x - adjustedEnd,
              naturalFollowingGap + gapAdjustment, 1e-6);
}

TEST(SVGTextElementCacheTests, SetPositionInvalidatesCache) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">AB</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  const Vector2d startBefore = ValueOrTestFailure(textElement.getStartPositionOfChar(0));
  EXPECT_NEAR(startBefore.x, 10.0, 0.5);

  // Change X position.
  textElement.setX(Lengthd(50.0, Lengthd::Unit::Px));
  const Vector2d startAfter = ValueOrTestFailure(textElement.getStartPositionOfChar(0));
  EXPECT_NEAR(startAfter.x, 50.0, 0.5);
}

// Regression: the editor's font controls write presentation attributes onto the selected `<text>`
// element (`font-size`, `font-family`, `font-weight`, ...). Those are style inputs to text layout,
// so a write must drop the memoized `ComputedTextGeometryComponent` - both renderers draw straight
// out of that cache, and a stale entry makes every font control look like a no-op.
TEST(SVGTextElementCacheTests, FontSizeAttributeChangeInvalidatesCache) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABCDEF</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  // Prime the cache, the way the editor does when it measures the selection bounds.
  const double lengthBefore = textElement.getComputedTextLength();
  ASSERT_GT(lengthBefore, 0.0);

  textElement.setAttribute("font-size", "24px");

  // Doubling the font size doubles the advance width.
  EXPECT_THAT(textElement.getComputedTextLength(),
              testing::DoubleNear(lengthBefore * 2.0, lengthBefore * 0.05));
}

TEST(SVGTextElementCacheTests, TextAnchorAttributeChangeInvalidatesCache) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px">ABCDEF</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  const double length = textElement.getComputedTextLength();
  ASSERT_GT(length, 0.0);
  ASSERT_THAT(
      textElement.getStartPositionOfChar(0),
      testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(100.0, 0.5))));

  textElement.setAttribute("text-anchor", "end");

  // `text-anchor: end` puts the *end* of the run on the anchor point.
  EXPECT_THAT(textElement.getStartPositionOfChar(0),
              testing::Optional(
                  testing::Field("x", &Vector2d::x, testing::DoubleNear(100.0 - length, 0.5))));
}

TEST(SVGTextElementCacheTests, StyleAttributeChangeInvalidatesCache) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABCDEF</text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  const double lengthBefore = textElement.getComputedTextLength();
  ASSERT_GT(lengthBefore, 0.0);

  textElement.setStyle("font-size: 24px");

  EXPECT_THAT(textElement.getComputedTextLength(),
              testing::DoubleNear(lengthBefore * 2.0, lengthBefore * 0.05));
}

// `font-size` inherits, so a write on an ancestor group must invalidate the text roots beneath it.
TEST(SVGTextElementCacheTests, InheritedFontChangeOnAncestorInvalidatesCache) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <g id="g">
        <text id="t" x="10" y="20" font-family="fallback-font">ABCDEF</text>
      </g>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto group = doc.querySelector("#g").value();
  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  group.setAttribute("font-size", "12px");
  const double lengthBefore = textElement.getComputedTextLength();
  ASSERT_GT(lengthBefore, 0.0);

  group.setAttribute("font-size", "24px");

  EXPECT_THAT(textElement.getComputedTextLength(),
              testing::DoubleNear(lengthBefore * 2.0, lengthBefore * 0.05));
}

// A write on a `<tspan>` must invalidate the enclosing `<text>` root's layout, not just its own.
TEST(SVGTextElementCacheTests, TSpanFontSizeAttributeChangeInvalidatesParent) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="root" x="10" y="20" font-family="fallback-font" font-size="12px"
        ><tspan id="span">ABC</tspan></text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto root = doc.querySelector("#root")->cast<SVGTextElement>();
  auto span = doc.querySelector("#span")->cast<SVGTSpanElement>();

  const double lengthBefore = root.getComputedTextLength();
  ASSERT_GT(lengthBefore, 0.0);

  span.setAttribute("font-size", "24px");

  EXPECT_THAT(root.getComputedTextLength(),
              testing::DoubleNear(lengthBefore * 2.0, lengthBefore * 0.05));
}

TEST(SVGTextElementCacheTests, TSpanPositionChangeInvalidatesParent) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="root" x="10" y="20" font-family="fallback-font" font-size="12px">
        A<tspan id="span">B</tspan>
      </text>
    </svg>
  )-",
                                       kExperimentalOptions);

  auto span = doc.querySelector("#span")->cast<SVGTSpanElement>();

  // Prime the cache.
  const Vector2d spanStartBefore = ValueOrTestFailure(span.getStartPositionOfChar(0));

  // Change dx on the tspan.
  span.setDx(Lengthd(20.0, Lengthd::Unit::Px));
  const Vector2d spanStartAfter = ValueOrTestFailure(span.getStartPositionOfChar(0));
  // The span's character should have moved by ~20px.
  EXPECT_NEAR(spanStartAfter.x - spanStartBefore.x, 20.0, 1.0);
}

// ── getRotationOfChar tests ─────────────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, GetRotationOfCharWithRotateAttribute) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px"
            rotate="0 45 90">ABC</text>
    </svg>
  )-");

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  EXPECT_THAT(textElement.getRotationOfChar(0), testing::Optional(testing::DoubleEq(0.0)));
  EXPECT_THAT(textElement.getRotationOfChar(1), testing::Optional(testing::DoubleEq(45.0)));
  EXPECT_THAT(textElement.getRotationOfChar(2), testing::Optional(testing::DoubleEq(90.0)));
}

TEST(SVGTextElementPublicApiTests, GetRotationOfCharLastValueRepeats) {
  // Per SVG spec, the last rotate value is reused for remaining characters.
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px"
            rotate="15">ABCD</text>
    </svg>
  )-");

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  // All characters should get the single rotate value of 15.
  EXPECT_THAT(textElement.getRotationOfChar(0), testing::Optional(testing::DoubleEq(15.0)));
  EXPECT_THAT(textElement.getRotationOfChar(1), testing::Optional(testing::DoubleEq(15.0)));
  EXPECT_THAT(textElement.getRotationOfChar(2), testing::Optional(testing::DoubleEq(15.0)));
  EXPECT_THAT(textElement.getRotationOfChar(3), testing::Optional(testing::DoubleEq(15.0)));
}

// ── Word-spacing tests ──────────────────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, WordSpacingAffectsCharacterPositions) {
  SVGDocument docNoSpacing = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">Hi World</text>
    </svg>
  )-");

  SVGDocument docWithSpacing = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px"
            style="word-spacing: 20px">Hi World</text>
    </svg>
  )-");

  auto textNoSpacing = docNoSpacing.querySelector("#t")->cast<SVGTextElement>();
  auto textWithSpacing = docWithSpacing.querySelector("#t")->cast<SVGTextElement>();

  // The character after the space ("W" at index 3) should be shifted right by the word-spacing.
  const double posWithout = ValueOrTestFailure(textNoSpacing.getStartPositionOfChar(3)).x;
  const double posWith = ValueOrTestFailure(textWithSpacing.getStartPositionOfChar(3)).x;

  // Word-spacing of 20px should shift characters after the space by ~20px.
  EXPECT_NEAR(posWith - posWithout, 20.0, 1.0);
}

// ── Letter-spacing tests ────────────────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, LetterSpacingAffectsCharacterPositions) {
  SVGDocument docNoSpacing = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABC</text>
    </svg>
  )-");

  SVGDocument docWithSpacing = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px"
            style="letter-spacing: 10px">ABC</text>
    </svg>
  )-");

  auto textNoSpacing = docNoSpacing.querySelector("#t")->cast<SVGTextElement>();
  auto textWithSpacing = docWithSpacing.querySelector("#t")->cast<SVGTextElement>();

  // The third character 'C' (index 2) should be shifted right by letter-spacing * 2 (two gaps).
  const double posWithout = ValueOrTestFailure(textNoSpacing.getStartPositionOfChar(2)).x;
  const double posWith = ValueOrTestFailure(textWithSpacing.getStartPositionOfChar(2)).x;

  // Letter-spacing of 10px applied twice (A->B and B->C) should shift C by ~20px.
  EXPECT_NEAR(posWith - posWithout, 20.0, 1.0);
}

// ── Text-anchor tests ───────────────────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, TextAnchorMiddleShiftsStartPosition) {
  SVGDocument docStart = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px"
            text-anchor="start">ABC</text>
    </svg>
  )-");

  SVGDocument docMiddle = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px"
            text-anchor="middle">ABC</text>
    </svg>
  )-");

  auto textStart = docStart.querySelector("#t")->cast<SVGTextElement>();
  auto textMiddle = docMiddle.querySelector("#t")->cast<SVGTextElement>();

  const double startX = ValueOrTestFailure(textStart.getStartPositionOfChar(0)).x;
  const double middleX = ValueOrTestFailure(textMiddle.getStartPositionOfChar(0)).x;

  // With text-anchor:middle, the text is shifted left by half the text length.
  const double textLen = textStart.getComputedTextLength();
  EXPECT_NEAR(startX - middleX, textLen / 2.0, 1.0);
}

TEST(SVGTextElementPublicApiTests, TextAnchorEndShiftsStartPosition) {
  SVGDocument docStart = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px"
            text-anchor="start">ABC</text>
    </svg>
  )-");

  SVGDocument docEnd = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px"
            text-anchor="end">ABC</text>
    </svg>
  )-");

  auto textStart = docStart.querySelector("#t")->cast<SVGTextElement>();
  auto textEnd = docEnd.querySelector("#t")->cast<SVGTextElement>();

  const double startX = ValueOrTestFailure(textStart.getStartPositionOfChar(0)).x;
  const double endX = ValueOrTestFailure(textEnd.getStartPositionOfChar(0)).x;

  // With text-anchor:end, the text is shifted left by the full text length.
  const double textLen = textStart.getComputedTextLength();
  EXPECT_NEAR(startX - endX, textLen, 1.0);
}

// `start` and `end` name logical edges: an rtl chunk starts at its right edge, so its default
// anchor places the text where an ltr `end` anchor does, and its `end` where an ltr `start` does.
TEST(SVGTextElementPublicApiTests, RtlDirectionMirrorsStartAndEndAnchors) {
  const auto firstCharacterX = [](std::string_view attributes) {
    SVGDocument document =
        instantiateSubtree(std::string(R"-(<svg viewBox="0 0 300 40">
      <g )-") + std::string(attributes) +
                           R"-(><text id="t" x="100" y="20" font-family="fallback-font"
        font-size="12px">ABC</text></g>
    </svg>)-");
    return ValueOrTestFailure(
               document.querySelector("#t")->cast<SVGTextElement>().getStartPositionOfChar(0))
        .x;
  };

  const double ltrStart = firstCharacterX(R"(text-anchor="start")");
  const double ltrMiddle = firstCharacterX(R"(text-anchor="middle")");
  const double ltrEnd = firstCharacterX(R"(text-anchor="end")");
  ASSERT_THAT(ltrStart - ltrEnd, testing::Gt(10.0)) << "the anchors must be distinguishable";

  // Both properties inherit from the group into the text.
  EXPECT_THAT(firstCharacterX(R"(direction="rtl")"), testing::DoubleNear(ltrEnd, 1e-6));
  EXPECT_THAT(firstCharacterX(R"(direction="rtl" text-anchor="end")"),
              testing::DoubleNear(ltrStart, 1e-6));
  EXPECT_THAT(firstCharacterX(R"(direction="rtl" text-anchor="middle")"),
              testing::DoubleNear(ltrMiddle, 1e-6));
  // The CSS declaration matches the presentation attribute.
  EXPECT_THAT(firstCharacterX(R"(style="direction: rtl")"), testing::DoubleNear(ltrEnd, 1e-6));
}

// A chunk that starts without an absolute x continues from the current text position. A
// right-to-left pen runs leftward from the chunk origin, so it ends one chunk width left of it;
// anchoring applies afterwards and does not move that position. Trailing spacing lands on the
// leftward side, while `dx` stays a physical shift.
TEST(SVGTextElementPublicApiTests, RtlChunkWithoutAbsoluteXContinuesLeftward) {
  struct Layout {
    double aStart, bEnd, cStart, dEnd;
  };
  const auto layOut = [](std::string_view textAttributes, std::string_view tspanAttributes) {
    SVGDocument document =
        instantiateSubtree(std::string(R"-(<svg viewBox="0 0 300 60">
      <text id="t" x="200" y="20" font-family="fallback-font" font-size="12px" )-") +
                           std::string(textAttributes) + R"-(>AB<tspan y="40" )-" +
                           std::string(tspanAttributes) + R"-(>CD</tspan></text></svg>)-");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    return Layout{ValueOrTestFailure(text.getStartPositionOfChar(0)).x,
                  ValueOrTestFailure(text.getEndPositionOfChar(1)).x,
                  ValueOrTestFailure(text.getStartPositionOfChar(2)).x,
                  ValueOrTestFailure(text.getEndPositionOfChar(3)).x};
  };
  const Layout ltr = layOut("", "");
  const double widthAB = ltr.bEnd - ltr.aStart;
  const double widthCD = ltr.dEnd - ltr.cStart;
  EXPECT_THAT(ltr.cStart, testing::DoubleNear(ltr.bEnd, 1e-6)) << "ltr: CD starts where AB ends";

  // start: AB ends at 200, so the pen ends at its left edge and CD ends there.
  const Layout start = layOut(R"(direction="rtl")", "");
  EXPECT_THAT(start.bEnd, testing::DoubleNear(200.0, 1e-6));
  EXPECT_THAT(start.dEnd, testing::DoubleNear(200.0 - widthAB, 1e-6));
  EXPECT_THAT(start.cStart, testing::Lt(start.aStart)) << "CD is left of AB";

  // middle: the pen still ends one AB width left of 200, and CD centers there.
  const Layout middle = layOut(R"(direction="rtl" text-anchor="middle")", "");
  EXPECT_THAT((middle.cStart + middle.dEnd) / 2.0, testing::DoubleNear(200.0 - widthAB, 1e-6));

  // end: AB starts at 200; CD starts at the pen end, one AB width left of 200.
  const Layout endAnchor = layOut(R"(direction="rtl" text-anchor="end")", "");
  EXPECT_THAT(endAnchor.aStart, testing::DoubleNear(200.0, 1e-6));
  EXPECT_THAT(endAnchor.cStart, testing::DoubleNear(200.0 - widthAB, 1e-6));

  // Trailing letter-spacing separates CD from AB on the left, by the gap ltr leaves on the right.
  const Layout ltrSpaced = layOut(R"(letter-spacing="3")", "");
  const Layout rtlSpaced = layOut(R"(direction="rtl" letter-spacing="3")", "");
  const double gap = ltrSpaced.cStart - ltrSpaced.bEnd;
  ASSERT_THAT(gap, testing::Gt(1.0)) << "letter-spacing must leave a visible gap";
  EXPECT_THAT(rtlSpaced.aStart - rtlSpaced.dEnd, testing::DoubleNear(gap, 1e-6));

  // Unpositioned ltr chunks in an rtl paragraph still follow the paragraph leftward: CD ends at
  // AB's left edge, and EF ends at CD's left edge.
  {
    SVGDocument document = instantiateSubtree(R"-(<svg viewBox="0 0 300 80">
      <text id="t" x="200" y="20" font-family="fallback-font" font-size="12px" direction="rtl">AB<tspan
        direction="ltr" y="40">CD</tspan><tspan direction="ltr" y="60">EF</tspan></text></svg>)-");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    EXPECT_THAT(
        text.getEndPositionOfChar(3),
        testing::Optional(testing::Field(
            "x", &Vector2d::x,
            testing::DoubleNear(ValueOrTestFailure(text.getStartPositionOfChar(0)).x, 1e-6))))
        << "CD ends at AB's pen end, its left edge";
    EXPECT_THAT(
        text.getEndPositionOfChar(5),
        testing::Optional(testing::Field(
            "x", &Vector2d::x,
            testing::DoubleNear(ValueOrTestFailure(text.getStartPositionOfChar(2)).x, 1e-6))))
        << "EF ends where CD starts";
  }

  // dx is a physical shift: it moves CD right even in an rtl paragraph.
  const Layout shifted = layOut(R"(direction="rtl")", R"(dx="5")");
  EXPECT_THAT(shifted.dEnd, testing::DoubleNear(start.dEnd + 5.0, 1e-6));
  EXPECT_THAT(shifted.dEnd - shifted.cStart, testing::DoubleNear(widthCD, 1e-6));
}

// Unpositioned chunks follow the paragraph direction of the `<text>` element, not their own: in a
// left-to-right paragraph an rtl chunk without an absolute x starts at the current text position
// and extends rightward, and the pen leaves it at its right edge.
TEST(SVGTextElementPublicApiTests, RtlChunkInLtrParagraphContinuesRightward) {
  SVGDocument document = instantiateSubtree(R"-(<svg viewBox="0 0 300 80">
    <text id="t" x="20" y="20" font-family="fallback-font" font-size="12px">AB<tspan
      direction="rtl" y="40">CD</tspan><tspan y="60">EF</tspan></text></svg>)-");
  const auto text = document.querySelector("#t")->cast<SVGTextElement>();
  const double abEnd = ValueOrTestFailure(text.getEndPositionOfChar(1)).x;
  const double cdLeft = std::min(ValueOrTestFailure(text.getStartPositionOfChar(2)).x,
                                 ValueOrTestFailure(text.getEndPositionOfChar(3)).x);
  const double cdRight = std::max(ValueOrTestFailure(text.getStartPositionOfChar(2)).x,
                                  ValueOrTestFailure(text.getEndPositionOfChar(3)).x);
  EXPECT_THAT(cdLeft, testing::DoubleNear(abEnd, 1e-6)) << "CD starts at AB's right edge";
  EXPECT_THAT(
      text.getStartPositionOfChar(4),
      testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(cdRight, 1e-6))))
      << "EF continues at CD's right edge";
}

// CSS Text 3 section 5.5: any character with the BK or NL line breaking class is a forced line
// break, regardless of the `white-space` value.
TEST(SVGTextElementPublicApiTests, UnicodeForcedBreaksStartANewLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Returns the start positions of `A` and `B`, which one separator character divides.
  const auto layOut = [](std::string_view separator, std::string_view whiteSpace) {
    SVGDocument document = instantiateSubtree(
        std::string(R"-(<svg viewBox="0 0 100 100"><text id="t" x="10" y="20" )-") +
        R"-(font-family="fallback-font" font-size="12px" white-space=")-" +
        std::string(whiteSpace) + "\">A" + std::string(separator) + "B</text></svg>");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    return std::pair(ValueOrTestFailure(text.getStartPositionOfChar(0)),
                     ValueOrTestFailure(text.getStartPositionOfChar(2)));
  };

  const auto expectNewLine = [&](std::string_view separator, std::string_view whiteSpace) {
    SCOPED_TRACE(testing::Message() << separator << " with white-space: " << whiteSpace);
    const auto [a, b] = layOut(separator, whiteSpace);
    EXPECT_THAT(b.x, testing::DoubleNear(a.x, 1e-6)) << "B starts at the line start";
    EXPECT_THAT(b.y, testing::Gt(a.y)) << "B is on the next line";
  };

  // A preserved line feed shows the expected placement.
  expectNewLine("&#x0A;", "pre");

  for (const std::string_view separator : {"&#x85;", "&#x2028;", "&#x2029;"}) {
    for (const std::string_view whiteSpace : {"normal", "nowrap", "pre"}) {
      expectNewLine(separator, whiteSpace);
    }
  }
}

/// Lays out \p content in a `#t` element at (50, 20) with \p attributes.
SVGDocument LayOutTextWithBreak(std::string_view attributes, std::string_view content) {
  return instantiateSubtree(
      std::string(R"-(<svg viewBox="0 0 100 100"><text id="t" x="50" y="20" )-") +
      R"-(font-family="fallback-font" font-size="12px" )-" + std::string(attributes) + ">" +
      std::string(content) + "</text></svg>");
}

/// The start position of character \p index of the `#t` element.
Vector2d StartOfChar(SVGDocument& document, long index) {
  return ValueOrTestFailure(
      document.querySelector("#t")->cast<SVGTextElement>().getStartPositionOfChar(index));
}

// U+000B and U+000C have the BK line breaking class too. XML cannot hold them, so only text that
// the DOM changes has them.
TEST(SVGTextElementPublicApiTests, ControlCharactersSetThroughTheDomStartANewLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view content : {"A\vB", "A\fB"}) {
    for (const std::string_view whiteSpace : {"normal", "nowrap", "pre"}) {
      SCOPED_TRACE(testing::Message() << (content[1] == '\v' ? "U+000B" : "U+000C")
                                      << " with white-space: " << whiteSpace);
      SVGDocument document =
          LayOutTextWithBreak("white-space=\"" + std::string(whiteSpace) + "\"", "");
      auto text = document.querySelector("#t")->cast<SVGTextElement>();
      text.appendText(content);

      ASSERT_THAT(text.getNumberOfChars(), testing::Eq(3));
      const Vector2d a = StartOfChar(document, 0);
      const Vector2d b = StartOfChar(document, 2);
      EXPECT_THAT(b.x, testing::DoubleNear(a.x, 1e-6)) << "B starts at the line start";
      EXPECT_THAT(b.y, testing::Gt(a.y)) << "B is on the next line";
    }
  }
}

// CSS Text 3 section 4.1.2 removes collapsible spaces at the end and at the start of a line, also
// those in other elements.
TEST(SVGTextElementPublicApiTests, UnicodeForcedBreaksRemoveTheSpacesAroundThem) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view separator : {"&#x85;", "&#x2028;", "&#x2029;"}) {
    for (const std::string& content : {"A  " + std::string(separator) + "  B",
                                       "A <tspan> " + std::string(separator) + " </tspan> B"}) {
      SCOPED_TRACE(content);
      SVGDocument document = LayOutTextWithBreak("", content);
      EXPECT_THAT(document.querySelector("#t")->cast<SVGTextElement>().getNumberOfChars(),
                  testing::Eq(3));
      const Vector2d a = StartOfChar(document, 0);
      const Vector2d b = StartOfChar(document, 2);
      EXPECT_THAT(b.x, testing::DoubleNear(a.x, 1e-6)) << "B starts at the line start";
      EXPECT_THAT(b.y, testing::Gt(a.y)) << "B is on the next line";
    }
  }
}

TEST(SVGTextElementPublicApiTests, UnicodeForcedBreaksStartANewVerticalLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view separator : {"&#x85;", "&#x2028;", "&#x2029;"}) {
    for (const std::string_view writingMode : {"vertical-rl", "vertical-lr"}) {
      SCOPED_TRACE(testing::Message() << separator << " in " << writingMode);
      SVGDocument document = LayOutTextWithBreak(
          "writing-mode=\"" + std::string(writingMode) + "\"", "A" + std::string(separator) + "B");
      const Vector2d a = StartOfChar(document, 0);
      const Vector2d b = StartOfChar(document, 2);
      EXPECT_THAT(b.y, testing::DoubleNear(a.y, 1e-6)) << "B starts at the line start";
      const double towardNextLine = writingMode == "vertical-lr" ? 1.0 : -1.0;
      EXPECT_THAT((b.x - a.x) * towardNextLine, testing::Gt(1.0)) << "B is on the next line";
    }
  }
}

// UAX #9 rule P1: U+0085 and U+2029 separate paragraphs, so `ab.` finds its own direction. U+2028
// only separates lines, so `ab.` keeps the right-to-left direction of the Hebrew letter.
TEST(SVGTextElementPublicApiTests, UnicodeForcedBreaksEndABidiParagraphExceptLineSeparator) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layOut = [](std::string_view separator) {
    return LayOutTextWithBreak(R"(unicode-bidi="plaintext")",
                               "&#x5d0;" + std::string(separator) + "ab.");
  };
  for (const std::string_view separator : {"&#x85;", "&#x2029;"}) {
    SCOPED_TRACE(separator);
    SVGDocument document = layOut(separator);
    EXPECT_THAT(StartOfChar(document, 2).y, testing::Gt(StartOfChar(document, 0).y));
    EXPECT_THAT(StartOfChar(document, 4).x, testing::Gt(StartOfChar(document, 3).x))
        << "the period is on the right of the word";
  }
  SVGDocument document = layOut("&#x2028;");
  EXPECT_THAT(StartOfChar(document, 2).y, testing::Gt(StartOfChar(document, 0).y));
  EXPECT_THAT(StartOfChar(document, 4).x, testing::Lt(StartOfChar(document, 3).x))
      << "the period is on the left of the word";
}

// SVG 2 section 11.5, "resolve text length", skips a node that has a forced line break.
TEST(SVGTextElementPublicApiTests, TextLengthDoesNotApplyToTextWithAUnicodeForcedBreak) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view separator : {"&#x85;", "&#x2028;", "&#x2029;"}) {
    SCOPED_TRACE(separator);
    const std::string content = "AB" + std::string(separator) + "CD";
    SVGDocument plain = LayOutTextWithBreak("", content);
    SVGDocument stretched = LayOutTextWithBreak(R"(textLength="90")", content);
    for (const long index : {0, 1, 3, 4}) {
      EXPECT_THAT(StartOfChar(stretched, index),
                  Vector2Near(StartOfChar(plain, index).x, StartOfChar(plain, index).y))
          << "character " << index;
    }
  }
}

MATCHER(IsInIncreasingOrder, "is in increasing order") {
  return std::is_sorted(arg.begin(), arg.end());
}

/// The horizontal center of each of the first \p count characters of the `#t` element. Centers do
/// not depend on which edge a right-to-left character reports as its start.
std::vector<double> CharacterCenters(SVGDocument& document, long count) {
  const auto text = document.querySelector("#t")->cast<SVGTextElement>();
  std::vector<double> centers;
  for (long index = 0; index < count; ++index) {
    const Box2d extent = ValueOrTestFailure(text.getExtentOfChar(index));
    centers.push_back((extent.topLeft.x + extent.bottomRight.x) / 2.0);
  }
  return centers;
}

// `unicode-bidi` on a `tspan` places bidi controls around its content, as the CSS Writing Modes
// table defines; `direction` picks each control's direction.
TEST(SVGTextElementPublicApiTests, TspanUnicodeBidiEnclosesItsContentInControls) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Returns the centers of the six characters of "ab" + "cd" (the tspan) + "ef".
  const auto layOut = [](std::string_view textAttributes, std::string_view tspanAttributes) {
    SVGDocument document = instantiateSubtree(
        std::string(R"-(<svg viewBox="0 0 300 40"><text id="t" x="20" y="20" )-") +
        R"-(font-family="fallback-font" font-size="12px" )-" + std::string(textAttributes) +
        R"-(>ab<tspan )-" + std::string(tspanAttributes) + R"-(>cd</tspan>ef</text></svg>)-");
    return CharacterCenters(document, 6);
  };

  ASSERT_THAT(layOut("", ""), IsInIncreasingOrder());
  // `direction` alone, or `unicode-bidi: normal`, adds no controls around Latin letters.
  EXPECT_THAT(layOut("", R"(direction="rtl")"), IsInIncreasingOrder());
  EXPECT_THAT(layOut("", R"(direction="rtl" unicode-bidi="embed")"), IsInIncreasingOrder())
      << "an rtl embedding keeps left-to-right letters in order";

  for (const std::string_view value : {"bidi-override", "isolate-override"}) {
    SCOPED_TRACE(value);
    const auto x =
        layOut("", std::string(R"(direction="rtl" unicode-bidi=")") + std::string(value) + "\"");
    // Only the tspan's own letters run right to left, between `b` and `e`.
    EXPECT_THAT(x[3], testing::Lt(x[2])) << "d is left of c";
    EXPECT_THAT(x[1], testing::Lt(x[3])) << "the override stays after b";
    EXPECT_THAT(x[2], testing::Lt(x[4])) << "and before e";
  }

  // A left-to-right override inside a right-to-left override keeps its own letters in order.
  {
    SVGDocument document = instantiateSubtree(R"-(<svg viewBox="0 0 300 40"><text id="t" x="200"
      y="20" font-family="fallback-font" font-size="12px" direction="rtl"
      unicode-bidi="bidi-override">ab<tspan direction="ltr" unicode-bidi="isolate-override">cd</tspan>ef</text></svg>)-");
    const auto x = CharacterCenters(document, 4);
    EXPECT_THAT(x[3], testing::Gt(x[2])) << "d stays right of c";
    EXPECT_THAT(x[1], testing::Lt(x[0])) << "the enclosing override still reverses ab";
  }
}

// `unicode-bidi: plaintext` on a `tspan` isolates its content with a direction detected from its
// first strong character (FSI ... PDI), where `isolate` uses the element's `direction`.
TEST(SVGTextElementPublicApiTests, PlaintextTspanIsolatesWithItsDetectedDirection) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layOut = [](std::string_view unicodeBidi) {
    SVGDocument document = instantiateSubtree(
        std::string(R"-(<svg viewBox="0 0 300 40"><text id="t" x="20" y="20" )-") +
        R"-(font-family="fallback-font" font-size="12px">ab<tspan direction="rtl" )-" +
        "unicode-bidi=\"" + std::string(unicodeBidi) + R"-(">!c</tspan></text></svg>)-");
    return CharacterCenters(document, 4);
  };
  // In an rtl isolate the leading `!` takes the isolate's direction and lands right of `c`.
  const auto isolated = layOut("isolate");
  EXPECT_THAT(isolated[2], testing::Gt(isolated[3])) << "! is right of c";
  // Plaintext detects `c`, a left-to-right letter, so `!` stays before it.
  EXPECT_THAT(layOut("plaintext"), IsInIncreasingOrder());
}

// Embeddings nested past the UAX #9 maximum depth of 125 overflow: the innermost override no
// longer opens a level, while the same override at a shallow depth still reverses its letters.
TEST(SVGTextElementPublicApiTests, OverrideNestedPastTheMaximumDepthIsIgnored) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layOut = [](int depth) {
    std::string markup = R"-(<svg viewBox="0 0 300 40"><text id="t" x="20" y="20" )-"
                         R"-(font-family="fallback-font" font-size="12px">)-";
    for (int level = 0; level < depth; ++level) {
      markup += level % 2 == 0 ? R"(<tspan direction="rtl" unicode-bidi="embed">)"
                               : R"(<tspan direction="ltr" unicode-bidi="embed">)";
    }
    markup += R"(<tspan direction="rtl" unicode-bidi="bidi-override">ab</tspan>)";
    for (int level = 0; level < depth; ++level) {
      markup += "</tspan>";
    }
    markup += "</text></svg>";
    SVGDocument document = instantiateSubtree(markup);
    return CharacterCenters(document, 2);
  };
  const auto shallow = layOut(3);
  EXPECT_THAT(shallow[1], testing::Lt(shallow[0])) << "the override reverses ab";
  EXPECT_THAT(layOut(130), IsInIncreasingOrder()) << "the overflowing override is ignored";
}

// An element whose override spans an absolute position closes its controls at the end of one
// paragraph and reopens them in the next, so both chunks run right to left.
TEST(SVGTextElementPublicApiTests, TspanOverrideReopensAcrossChunks) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = instantiateSubtree(R"-(<svg viewBox="0 0 300 40"><text id="t" x="20"
    y="20" font-family="fallback-font" font-size="12px"><tspan direction="rtl"
    unicode-bidi="bidi-override" x="20 120">abc</tspan></text></svg>)-");
  const auto x = CharacterCenters(document, 3);
  EXPECT_THAT(x[1], testing::Gt(100.0)) << "b is in the second chunk";
  EXPECT_THAT(x[2], testing::Lt(x[1])) << "c is left of b inside the second chunk";
}

// `unicode-bidi: plaintext` on the `<text>` element takes each paragraph's base direction from
// its first strong character instead of `direction`.
TEST(SVGTextElementPublicApiTests, PlaintextDetectsTheParagraphBaseDirection) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Returns the start positions of `b` and of the period in "ab.".
  const auto layOut = [](std::string_view attributes) {
    SVGDocument document = instantiateSubtree(
        std::string(R"-(<svg viewBox="0 0 300 40"><text id="t" x="100" y="20" )-") +
        R"-(font-family="fallback-font" font-size="12px" )-" + std::string(attributes) +
        R"-(>ab.</text></svg>)-");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    return std::pair(ValueOrTestFailure(text.getStartPositionOfChar(1)).x,
                     ValueOrTestFailure(text.getStartPositionOfChar(2)).x);
  };
  {
    const auto [b, period] = layOut("");
    EXPECT_THAT(period, testing::Gt(b)) << "the period follows the word";
  }
  {
    // An rtl base sends the trailing neutral to the visual start of the line.
    const auto [b, period] = layOut(R"(direction="rtl")");
    EXPECT_THAT(period, testing::Lt(b)) << "the period moves left of the word";
  }
  {
    // Plaintext finds `a`, a left-to-right letter, first, so the period stays after the word.
    const auto [b, period] = layOut(R"(direction="rtl" unicode-bidi="plaintext")");
    EXPECT_THAT(period, testing::Gt(b)) << "the period follows the word";
  }
}

// Under `unicode-bidi: plaintext`, `text-anchor` and the continuation of an unpositioned chunk
// follow each paragraph's detected direction, as CSS resolves `start` and `end` against the
// paragraph's direction, not the `direction` property.
TEST(SVGTextElementPublicApiTests, PlaintextAnchorsAndContinuesInTheDetectedDirection) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  {
    // Both paragraphs detect left to right despite `direction="rtl"`: "ab" starts at x and "cd",
    // a chunk without an absolute x, continues rightward from its right edge.
    SVGDocument document = instantiateSubtree(R"-(<svg viewBox="0 0 300 80">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px" direction="rtl"
        unicode-bidi="plaintext">ab<tspan y="40">cd</tspan></text></svg>)-");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    EXPECT_THAT(
        text.getStartPositionOfChar(0),
        testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(100.0, 1e-6))))
        << "ab starts at x";
    EXPECT_THAT(text.getStartPositionOfChar(2),
                testing::Optional(testing::Field(
                    "x", &Vector2d::x,
                    testing::DoubleNear(ValueOrTestFailure(text.getEndPositionOfChar(1)).x, 1e-6))))
        << "cd continues at ab's right edge";
  }
  {
    // A Hebrew paragraph detects right to left despite the default `direction="ltr"`, so its
    // start, the right edge, sits at x.
    SVGDocument document = instantiateSubtree(R"-(<svg viewBox="0 0 300 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px"
        unicode-bidi="plaintext">&#x5d0;&#x5d1;</text></svg>)-");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    const std::vector<double> edges{ValueOrTestFailure(text.getStartPositionOfChar(0)).x,
                                    ValueOrTestFailure(text.getEndPositionOfChar(0)).x,
                                    ValueOrTestFailure(text.getStartPositionOfChar(1)).x,
                                    ValueOrTestFailure(text.getEndPositionOfChar(1)).x};
    const auto [left, right] = std::minmax_element(edges.begin(), edges.end());
    ASSERT_THAT(*right - *left, testing::Gt(1.0)) << "the letters have advances";
    EXPECT_THAT(*right, testing::DoubleNear(100.0, 1e-6)) << "the word's right edge is at x";
  }
}

/// The leftmost and rightmost start or end position of characters [first, first + count) of the
/// `#t` element.
std::pair<double, double> HorizontalSpan(SVGDocument& document, long first, long count) {
  const auto text = document.querySelector("#t")->cast<SVGTextElement>();
  std::vector<double> edges;
  for (long index = first; index < first + count; ++index) {
    edges.push_back(ValueOrTestFailure(text.getStartPositionOfChar(index)).x);
    edges.push_back(ValueOrTestFailure(text.getEndPositionOfChar(index)).x);
  }
  const auto [left, right] = std::minmax_element(edges.begin(), edges.end());
  return {*left, *right};
}

/// Lays out \p content in a `<text>` at x = 100 with `unicode-bidi: plaintext` and \p attributes.
SVGDocument LayOutPlaintext(std::string_view attributes, std::string_view content) {
  return instantiateSubtree(
      std::string(R"-(<svg viewBox="0 0 300 80"><text id="t" x="100" y="20" )-") +
      R"-(font-family="fallback-font" font-size="12px" unicode-bidi="plaintext" )-" +
      std::string(attributes) + ">" + std::string(content) + "</text></svg>");
}

// With no strong character, UAX #9 rule P3 gives a plaintext paragraph level 0, left to right,
// whatever `direction` says: the neutral text starts at x as a left-to-right chunk does.
TEST(SVGTextElementPublicApiTests, PlaintextWithoutStrongCharactersIsLeftToRight) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument plaintext = LayOutPlaintext(R"(direction="rtl")", "!?");
  const auto [left, right] = HorizontalSpan(plaintext, 0, 2);
  ASSERT_THAT(right - left, testing::Gt(1.0)) << "the characters have advances";
  EXPECT_THAT(left, testing::DoubleNear(100.0, 1e-6)) << "the text starts at x";

  SVGDocument rtl = instantiateSubtree(R"-(<svg viewBox="0 0 300 40"><text id="t" x="100"
    y="20" font-family="fallback-font" font-size="12px" direction="rtl">!?</text></svg>)-");
  EXPECT_THAT(HorizontalSpan(rtl, 0, 2).second, testing::DoubleNear(100.0, 1e-6))
      << "without plaintext the rtl base ends the text at x";
}

// `middle` centers a chunk on x in either detected direction, and `end` names the edge opposite
// the detected start: the left edge of a right-to-left paragraph, the right edge of a
// left-to-right one, whatever `direction` says.
TEST(SVGTextElementPublicApiTests, PlaintextMiddleAndEndAnchorsFollowTheDetectedDirection) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  {
    SVGDocument document = LayOutPlaintext(R"(text-anchor="end")", "&#x5d0;&#x5d1;");
    const auto [left, right] = HorizontalSpan(document, 0, 2);
    ASSERT_THAT(right - left, testing::Gt(1.0));
    EXPECT_THAT(left, testing::DoubleNear(100.0, 1e-6)) << "an rtl paragraph ends at its left";
  }
  {
    SVGDocument document = LayOutPlaintext(R"(text-anchor="end" direction="rtl")", "ab");
    EXPECT_THAT(HorizontalSpan(document, 0, 2).second, testing::DoubleNear(100.0, 1e-6))
        << "an ltr paragraph ends at its right";
  }
  for (const std::string_view content : {"ab", "&#x5d0;&#x5d1;"}) {
    SCOPED_TRACE(content);
    SVGDocument document = LayOutPlaintext(R"(text-anchor="middle" direction="rtl")", content);
    const auto [left, right] = HorizontalSpan(document, 0, 2);
    EXPECT_THAT((left + right) / 2.0, testing::DoubleNear(100.0, 1e-6)) << "centered on x";
  }
}

// SVG does not define how an unpositioned chunk continues from a paragraph of the opposite
// direction. Donner leaves the pen where the previous paragraph's direction ends it and starts
// the next chunk there at its own start edge, so the two chunks share that edge.
TEST(SVGTextElementPublicApiTests, PlaintextChunksOfOppositeDirectionsShareAnEdge) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  {
    // "ab" ends at its right edge; the Hebrew chunk starts there with its right edge.
    SVGDocument document = LayOutPlaintext("", R"(ab<tspan y="40">&#x5d0;&#x5d1;</tspan>)");
    const auto latin = HorizontalSpan(document, 0, 2);
    const auto hebrew = HorizontalSpan(document, 2, 2);
    EXPECT_THAT(latin.first, testing::DoubleNear(100.0, 1e-6));
    EXPECT_THAT(hebrew.second, testing::DoubleNear(latin.second, 1e-6));
  }
  {
    // The Hebrew chunk ends at its left edge; "ab" starts there with its left edge.
    SVGDocument document = LayOutPlaintext("", R"(&#x5d0;&#x5d1;<tspan y="40">ab</tspan>)");
    const auto hebrew = HorizontalSpan(document, 0, 2);
    const auto latin = HorizontalSpan(document, 2, 2);
    EXPECT_THAT(hebrew.second, testing::DoubleNear(100.0, 1e-6));
    EXPECT_THAT(latin.first, testing::DoubleNear(hebrew.first, 1e-6));
  }
}

// `unicode-bidi` is not inherited: an override on the `<text>` element reverses its letters, while
// the same override on an enclosing group leaves the text's normal reordering alone.
TEST(SVGTextElementPublicApiTests, BidiOverrideAppliesOnlyToTheTextElementItself) {
  const auto letterOrder = [](std::string_view groupAttributes, std::string_view textAttributes) {
    SVGDocument document = instantiateSubtree(
        std::string(R"-(<svg viewBox="0 0 300 40"><g )-") + std::string(groupAttributes) +
        R"-(><text id="t" x="100" y="20" font-family="fallback-font" font-size="12px" )-" +
        std::string(textAttributes) + R"-(>ab</text></g></svg>)-");
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    return ValueOrTestFailure(text.getStartPositionOfChar(1)).x -
           ValueOrTestFailure(text.getStartPositionOfChar(0)).x;
  };

  // Normal rtl reordering keeps the Latin word in order: `b` stays right of `a`.
  EXPECT_THAT(letterOrder(R"(direction="rtl")", ""), testing::Gt(0.0));
  if (IsTextBuiltIn()) {
    // The override on the text element runs every letter right to left.
    EXPECT_THAT(letterOrder(R"(direction="rtl")", R"(unicode-bidi="bidi-override")"),
                testing::Lt(0.0));
    EXPECT_THAT(letterOrder(R"(direction="rtl")", R"(unicode-bidi="isolate-override")"),
                testing::Lt(0.0));
  }
  // On the group it does not reach the text.
  EXPECT_THAT(letterOrder(R"(direction="rtl" unicode-bidi="bidi-override")", ""), testing::Gt(0.0));
  // A left-to-right override leaves left-to-right text unchanged.
  EXPECT_THAT(letterOrder("", R"(unicode-bidi="bidi-override")"), testing::Gt(0.0));
}

// ── Multiple tspan positioning tests ────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, MultipleTSpanPerCharacterPositioning) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 300 40">
      <text id="root" x="10 30" y="20" font-family="fallback-font" font-size="12px">
        A<tspan id="span" x="50 70">BC</tspan>
      </text>
    </svg>
  )-");

  auto root = doc.querySelector("#root")->cast<SVGTextElement>();

  // Character 'A' should be at x=10.
  EXPECT_THAT(root.getStartPositionOfChar(0),
              testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(10.0, 0.5))));

  // Character 'B' (first in tspan) should be at x=50 (tspan's own x overrides).
  EXPECT_THAT(root.getStartPositionOfChar(1),
              testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(50.0, 0.5))));

  // Character 'C' (second in tspan) should be at x=70.
  EXPECT_THAT(root.getStartPositionOfChar(2),
              testing::Optional(testing::Field("x", &Vector2d::x, testing::DoubleNear(70.0, 0.5))));
}

// ── convertToPath tests ─────────────────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, ConvertToPathReturnsPathPerGlyph) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABCD</text>
    </svg>
  )-");

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  const std::vector<Path> paths = textElement.convertToPath();
  // Each character should produce one path.
  EXPECT_EQ(static_cast<long>(paths.size()), textElement.getNumberOfChars());

  // Each path should be non-empty (all of A, B, C, D have outlines).
  for (const auto& path : paths) {
    EXPECT_FALSE(path.empty());
  }
}

// ── objectBoundingBox vs inkBoundingBox tests ───────────────────────────────

TEST(SVGTextElementPublicApiTests, ObjectBoundingBoxDiffersFromInkBoundingBox) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">Tg</text>
    </svg>
  )-");

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  const Box2d inkBounds = textElement.inkBoundingBox();
  const Box2d objectBounds = textElement.objectBoundingBox();

  // Both should be valid (non-empty) boxes.
  EXPECT_GT(inkBounds.width(), 0.0);
  EXPECT_GT(inkBounds.height(), 0.0);
  EXPECT_GT(objectBounds.width(), 0.0);
  EXPECT_GT(objectBounds.height(), 0.0);

  // objectBoundingBox accounts for line-height and baseline, so it should typically
  // be taller than the ink bounds. At minimum they should differ in some dimension.
  EXPECT_NE(inkBounds, objectBounds);
}

// ── getCharNumAtPosition tests ──────────────────────────────────────────────

TEST(SVGTextElementPublicApiTests, GetCharNumAtPositionFindsCorrectChar) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">ABC</text>
    </svg>
  )-");

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  // Use the center of each character's extent to verify lookup.
  for (long i = 0; i < textElement.getNumberOfChars(); ++i) {
    const Box2d extent =
        ValueOrTestFailure(textElement.getExtentOfChar(static_cast<std::size_t>(i)));
    const Vector2d center = (extent.topLeft + extent.bottomRight) * 0.5;
    EXPECT_EQ(textElement.getCharNumAtPosition(center), i) << "Failed for character index " << i;
  }
}

TEST(SVGTextElementPublicApiTests, GetCharNumAtPositionReturnsNegativeForMiss) {
  SVGDocument doc = instantiateSubtree(R"-(
    <svg viewBox="0 0 200 40">
      <text id="t" x="100" y="20" font-family="fallback-font" font-size="12px">A</text>
    </svg>
  )-");

  auto textElement = doc.querySelector("#t")->cast<SVGTextElement>();

  // A point far away from the text should return -1.
  EXPECT_EQ(textElement.getCharNumAtPosition(Vector2d(0.0, 0.0)), -1);
}

/// Holding the list of one attribute while reading others, or changing it, keeps its values.
TEST(SVGTextElementTests, PositionListsAreIndependentCopies) {
  auto text = instantiateSubtreeElementAs<SVGTextElement>(
      R"(<text x="1 2" y="3" dx="4 5" dy="6" rotate="7 8">AB</text>)", kExperimentalOptions);

  const auto& x = text->xList();
  const auto& y = text->yList();
  const auto& dx = text->dxList();
  const auto& dy = text->dyList();
  const auto& rotate = text->rotateList();
  text->setX(Lengthd(100));
  text->setRotate(200.0);

  EXPECT_THAT(x, testing::ElementsAre(Lengthd(1), Lengthd(2)));
  EXPECT_THAT(y, testing::ElementsAre(Lengthd(3)));
  EXPECT_THAT(dx, testing::ElementsAre(Lengthd(4), Lengthd(5)));
  EXPECT_THAT(dy, testing::ElementsAre(Lengthd(6)));
  EXPECT_THAT(rotate, testing::ElementsAre(7.0, 8.0));
  EXPECT_THAT(text->xList(), testing::ElementsAre(Lengthd(100)));
  EXPECT_THAT(text->rotateList(), testing::ElementsAre(200.0));
}

TEST(SVGTextElementPublicApiTests, XmlNodeRemoveTextChildClearsLayoutAndPixels) {
  constexpr std::string_view kWithText =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="40">)"
      R"(<text id="t" x="10" y="25" font-family="fallback-font" font-size="16px">Hello</text></svg>)";
  constexpr std::string_view kEmpty =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="40"><text id="t"/></svg>)";

  SVGDocument doc = instantiateSubtree(kWithText);
  auto text = doc.querySelector("#t")->cast<SVGTextElement>();
  ASSERT_EQ(text.getNumberOfChars(), 5);
  ASSERT_GT(text.getComputedTextLength(), 0.0);

  auto xmlText = xml::XMLNode::TryCast(text.entityHandle());
  ASSERT_THAT(xmlText, Ne(std::nullopt));
  auto dataChild = xmlText->firstChild();
  ASSERT_THAT(dataChild, Ne(std::nullopt));
  ASSERT_EQ(dataChild->type(), xml::XMLNode::Type::Data);
  dataChild->remove();

  EXPECT_EQ(text.textContent(), RcString(""));
  EXPECT_EQ(text.getNumberOfChars(), 0);
  EXPECT_DOUBLE_EQ(text.getComputedTextLength(), 0.0);

  SVGDocument emptyDoc = instantiateSubtree(kEmpty);
  EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
            RendererTestUtils::renderToAsciiImage(std::move(emptyDoc)).generated);
}

TEST(SVGTextElementPublicApiTests, XmlNodeInsertReplaceMoveAndSetValueRefreshTextLayout) {
  SVGDocument doc = instantiateSubtree(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
      R"(<defs><path id="p" d="M 0 20 L 100 20"/></defs>)"
      R"(<text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">)"
      R"(<tspan id="sp">A</tspan><textPath id="tp" href="#p">B</textPath>)"
      R"(<a id="link" href="#p">C</a></text>)"
      R"(<text id="dst" x="10" y="35" font-family="fallback-font" font-size="12px"></text>)"
      R"(<title id="ti">old-title</title><desc id="de">old-desc</desc>)"
      R"(<style id="st">rect { fill: red; }</style><rect id="r" width="10" height="10"/></svg>)");
  xml::XMLDocument xmlDoc = doc.xmlDocument();

  auto tspan = doc.querySelector("#sp")->cast<SVGTSpanElement>();
  auto textPath = doc.querySelector("#tp")->cast<SVGTextContentElement>();
  auto dst = doc.querySelector("#dst")->cast<SVGTextElement>();
  ASSERT_EQ(tspan.getNumberOfChars(), 1);
  ASSERT_EQ(textPath.getNumberOfChars(), 1);
  ASSERT_EQ(dst.getNumberOfChars(), 0);

  // Insert CDATA into <tspan> and replace Data inside <textPath>.
  auto tspanNode = *xml::XMLNode::TryCast(tspan.entityHandle());
  tspanNode.appendChild(xml::XMLNode::CreateCDataNode(xmlDoc, "Z"));
  EXPECT_EQ(tspan.getNumberOfChars(), 2);
  EXPECT_EQ(tspan.textContent(), RcString("AZ"));

  auto tpNode = *xml::XMLNode::TryCast(textPath.entityHandle());
  tpNode.replaceChild(xml::XMLNode::CreateDataNode(xmlDoc, "XY"), *tpNode.firstChild());
  EXPECT_EQ(textPath.getNumberOfChars(), 2);
  EXPECT_EQ(textPath.textContent(), RcString("XY"));

  // Move Data from <a> to <text id="dst">.
  auto link = doc.querySelector("#link")->cast<SVGTextContentElement>();
  auto linkNode = *xml::XMLNode::TryCast(link.entityHandle());
  auto dstNode = *xml::XMLNode::TryCast(dst.entityHandle());
  auto moved = *linkNode.firstChild();
  dstNode.appendChild(moved);
  EXPECT_EQ(link.getNumberOfChars(), 0);
  EXPECT_EQ(dst.getNumberOfChars(), 1);
  EXPECT_EQ(dst.textContent(), RcString("C"));

  // setValue on moved node updates <text id="dst">.
  moved.setValue("WXYZ");
  EXPECT_EQ(dst.getNumberOfChars(), 4);
  EXPECT_EQ(dst.textContent(), RcString("WXYZ"));

  // <title> and <desc> update DescriptiveTextComponent on Data removal.
  auto titleNode = *xml::XMLNode::TryCast(doc.querySelector("#ti")->entityHandle());
  titleNode.firstChild()->remove();
  EXPECT_EQ(
      doc.querySelector("#ti")->entityHandle().get<components::DescriptiveTextComponent>().text,
      RcString(""));
  auto descNode = *xml::XMLNode::TryCast(doc.querySelector("#de")->entityHandle());
  descNode.firstChild()->setValue("new-desc");
  EXPECT_EQ(
      doc.querySelector("#de")->entityHandle().get<components::DescriptiveTextComponent>().text,
      RcString("new-desc"));

  // <style> re-parses when its Data child is replaced.
  auto rect = doc.querySelector("#r").value();
  EXPECT_EQ(rect.getComputedStyle().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)))));
  auto styleNode = *xml::XMLNode::TryCast(doc.querySelector("#st")->entityHandle());
  styleNode.replaceChild(xml::XMLNode::CreateDataNode(xmlDoc, "rect { fill: lime; }"),
                         *styleNode.firstChild());
  EXPECT_EQ(rect.getComputedStyle().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0xFF, 0, 0xFF)))));
  EXPECT_EQ(doc.querySelector("#st")
                ->entityHandle()
                .get<components::StylesheetComponent>()
                .stylesheet.rules()
                .size(),
            1u);

  // removeChild, insertBefore, replaceChild with Comment and CData, and empty appendChild.
  auto commentNode = xml::XMLNode::CreateCommentNode(xmlDoc, "note");
  dstNode.replaceChild(commentNode, *dstNode.firstChild());
  EXPECT_EQ(dst.getNumberOfChars(), 0);
  EXPECT_EQ(dst.textContent(), RcString(""));

  dstNode.appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "tail"));
  EXPECT_EQ(dst.textContent(), RcString("tail"));
  dstNode.insertBefore(xml::XMLNode::CreateCDataNode(xmlDoc, "head-"), *dstNode.firstChild());
  EXPECT_EQ(dst.textContent(), RcString("head-tail"));
  dstNode.removeChild(*dstNode.firstChild());
  EXPECT_EQ(dst.textContent(), RcString("tail"));

  // Move <style> text out to <text id="dst"> and verify both parents match expectations.
  auto styleFirst = *styleNode.firstChild();
  dstNode.appendChild(styleFirst);
  EXPECT_EQ(doc.querySelector("#st")
                ->entityHandle()
                .get<components::StylesheetComponent>()
                .stylesheet.rules()
                .size(),
            0u);
  EXPECT_EQ(dst.textContent(), RcString("tailrect { fill: lime; }"));
  // Move it back into <style> and confirm rule count and computed fill restore.
  styleNode.appendChild(styleFirst);
  EXPECT_EQ(dst.textContent(), RcString("tail"));
  EXPECT_EQ(doc.querySelector("#st")
                ->entityHandle()
                .get<components::StylesheetComponent>()
                .stylesheet.rules()
                .size(),
            1u);
  EXPECT_EQ(rect.getComputedStyle().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0xFF, 0, 0xFF)))));

  // Compare rendered output of the mutated document against a fresh parse of equivalent markup.
  SVGDocument fresh = instantiateSubtree(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
      R"(<defs><path id="p" d="M 0 20 L 100 20"/></defs>)"
      R"(<text id="t" x="10" y="20" font-family="fallback-font" font-size="12px">)"
      R"(<tspan id="sp">AZ</tspan><textPath id="tp" href="#p">XY</textPath>)"
      R"(<a id="link" href="#p"></a></text>)"
      R"(<text id="dst" x="10" y="35" font-family="fallback-font" font-size="12px">tail</text>)"
      R"(<title id="ti"></title><desc id="de">new-desc</desc>)"
      R"(<style id="st">rect { fill: lime; }</style><rect id="r" width="10" height="10"/></svg>)");
  EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
            RendererTestUtils::renderToAsciiImage(std::move(fresh)).generated);
}

TEST(SVGTextElementPublicApiTests, XmlNodeDescriptiveElementEnforcesProjectedTextBudget) {
  constexpr std::size_t kLimit = 16384;
  SVGDocument doc = instantiateSubtree(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><title id="ti">ok</title><desc id="de">ok</desc></svg>)");
  auto& registry = doc.registry();
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = kLimit});

  xml::XMLDocument xmlDoc = doc.xmlDocument();
  const std::string huge(100000, 'z');

  auto title = doc.querySelector("#ti").value();
  auto titleNode = *xml::XMLNode::TryCast(title.entityHandle());
  titleNode.firstChild()->setValue(std::string_view(huge));
  EXPECT_TRUE(budget.securityStats().rejected);
  EXPECT_EQ(title.entityHandle().get<components::DescriptiveTextComponent>().text, RcString(""));

  auto desc = doc.querySelector("#de").value();
  auto descNode = *xml::XMLNode::TryCast(desc.entityHandle());
  descNode.appendChild(xml::XMLNode::CreateDataNode(xmlDoc, std::string_view(huge)));
  EXPECT_EQ(desc.entityHandle().get<components::DescriptiveTextComponent>().text, RcString(""));
  EXPECT_EQ(budget.securityStats().projectedTextBytes, 0u);
}

TEST(SVGTextElementPublicApiTests,
     XmlNodeAppendIntoEmptyStyleTitleAndDescCreatesComponentsAndRenders) {
  SVGDocument doc =
      instantiateSubtree(R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40">)"
                         R"(<style id="e"></style><title id="ti"></title><desc id="de"></desc>)"
                         R"(<rect id="r" width="20" height="20"/></svg>)");
  xml::XMLDocument xmlDoc = doc.xmlDocument();

  auto style = doc.querySelector("#e").value();
  auto title = doc.querySelector("#ti").value();
  auto desc = doc.querySelector("#de").value();
  auto rect = doc.querySelector("#r").value();

  xml::XMLNode::TryCast(style.entityHandle())
      ->appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "rect { fill: lime; }"));
  xml::XMLNode::TryCast(title.entityHandle())
      ->appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "My Title"));
  xml::XMLNode::TryCast(desc.entityHandle())
      ->appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "My Desc"));

  ASSERT_TRUE(style.entityHandle().all_of<components::StylesheetComponent>());
  EXPECT_EQ(style.entityHandle().get<components::StylesheetComponent>().stylesheet.rules().size(),
            1u);
  ASSERT_TRUE(title.entityHandle().all_of<components::DescriptiveTextComponent>());
  EXPECT_EQ(title.entityHandle().get<components::DescriptiveTextComponent>().text,
            RcString("My Title"));
  ASSERT_TRUE(desc.entityHandle().all_of<components::DescriptiveTextComponent>());
  EXPECT_EQ(desc.entityHandle().get<components::DescriptiveTextComponent>().text,
            RcString("My Desc"));
  EXPECT_EQ(rect.getComputedStyle().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0xFF, 0, 0xFF)))));

  SVGDocument fresh = instantiateSubtree(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40">)"
      R"(<style id="e">rect { fill: lime; }</style><title id="ti">My Title</title>)"
      R"(<desc id="de">My Desc</desc><rect id="r" width="20" height="20"/></svg>)");
  EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
            RendererTestUtils::renderToAsciiImage(std::move(fresh)).generated);
}

TEST(SVGTextElementPublicApiTests,
     XmlNodeInsertReplaceAndRemoveTspanBetweenDataAndCDataRendersInDomOrder) {
  // The default test canvas is 16x16 and shows only the first letter, so draw the whole text.
  const auto parseFullSize = [](std::string_view source) {
    return instantiateSubtree(source, parser::SVGParser::Options(), Vector2i(180, 60));
  };

  // Only a source view keeps comments.
  const auto openFullSize = [](std::string_view source) {
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    source::SourceView view = source::SourceView::Open(source, warnings).result();
    view.document().setCanvasSize(180, 60);
    return view;
  };

  // 1. Insert <tspan>X</tspan> between Data("A") and CData("B"), then remove it.
  {
    SVGDocument doc =
        parseFullSize(R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
                      R"(<defs><tspan id="x">X</tspan></defs>)"
                      R"(<text id="t" x="4" y="24" font-size="16">A<![CDATA[B]]></text></svg>)");
    auto text = doc.querySelector("#t").value().cast<SVGTextElement>();
    auto textNode = xml::XMLNode::TryCast(text.entityHandle());
    ASSERT_THAT(textNode, Ne(std::nullopt));
    auto cdataB = textNode->lastChild();
    ASSERT_THAT(cdataB, Ne(std::nullopt));
    ASSERT_EQ(cdataB->type(), xml::XMLNode::Type::CData);

    auto tspan = doc.querySelector("#x").value();
    auto tspanNode = xml::XMLNode::TryCast(tspan.entityHandle());
    ASSERT_THAT(tspanNode, Ne(std::nullopt));
    textNode->insertBefore(*tspanNode, *cdataB);

    SVGDocument freshAxb = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan>B</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAxb)).generated);

    tspanNode->remove();
    SVGDocument freshAb =
        parseFullSize(R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
                      R"(<defs></defs>)"
                      R"(<text id="t" x="4" y="24" font-size="16">AB</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAb)).generated);
  }

  // 2. Replace a comment between Data("A") and CData("B") with <tspan>X</tspan>.
  {
    source::SourceView view = openFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
        R"(<defs><tspan id="x">X</tspan></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">A<!--c--><![CDATA[B]]></text></svg>)");
    SVGDocument& doc = view.document();
    auto text = doc.querySelector("#t").value().cast<SVGTextElement>();
    auto textNode = xml::XMLNode::TryCast(text.entityHandle());
    ASSERT_THAT(textNode, Ne(std::nullopt));
    std::optional<xml::XMLNode> commentNode;
    for (std::optional<xml::XMLNode> child = textNode->firstChild(); child;
         child = child->nextSibling()) {
      if (child->type() == xml::XMLNode::Type::Comment) {
        commentNode = child;
        break;
      }
    }
    ASSERT_THAT(commentNode, Ne(std::nullopt));

    auto tspanNode = xml::XMLNode::TryCast(doc.querySelector("#x").value().entityHandle());
    ASSERT_THAT(tspanNode, Ne(std::nullopt));
    textNode->replaceChild(*tspanNode, *commentNode);

    SVGDocument freshAxb = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan>B</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAxb)).generated);
  }

  // 3. Insert <tspan>X</tspan> before a trailing comment after Data("A").
  {
    source::SourceView view =
        openFullSize(R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
                     R"(<defs><tspan id="x">X</tspan></defs>)"
                     R"(<text id="t" x="4" y="24" font-size="16">A<!--c--></text></svg>)");
    SVGDocument& doc = view.document();
    auto text = doc.querySelector("#t").value().cast<SVGTextElement>();
    auto textNode = xml::XMLNode::TryCast(text.entityHandle());
    ASSERT_THAT(textNode, Ne(std::nullopt));
    auto commentNode = textNode->lastChild();
    ASSERT_THAT(commentNode, Ne(std::nullopt));
    ASSERT_EQ(commentNode->type(), xml::XMLNode::Type::Comment);

    auto tspanNode = xml::XMLNode::TryCast(doc.querySelector("#x").value().entityHandle());
    ASSERT_THAT(tspanNode, Ne(std::nullopt));
    textNode->insertBefore(*tspanNode, *commentNode);

    SVGDocument freshAx = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan></text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAx)).generated);
  }

  // 4. Insert before first text child, move within same parent (before first -> between -> after
  // last), and remove + re-insert.
  {
    SVGDocument doc =
        parseFullSize(R"(<svg xmlns="http://www.w3.org/2000/svg" width="140" height="40">)"
                      R"(<defs><tspan id="x">X</tspan></defs>)"
                      R"(<text id="t" x="4" y="24" font-size="16">A<![CDATA[B]]></text></svg>)");
    auto text = doc.querySelector("#t").value().cast<SVGTextElement>();
    auto textNode = xml::XMLNode::TryCast(text.entityHandle());
    ASSERT_THAT(textNode, Ne(std::nullopt));
    auto firstData = textNode->firstChild();
    auto cdataB = textNode->lastChild();
    ASSERT_THAT(firstData, Ne(std::nullopt));
    ASSERT_THAT(cdataB, Ne(std::nullopt));

    auto tspan = doc.querySelector("#x").value();
    auto tspanNode = xml::XMLNode::TryCast(tspan.entityHandle());
    ASSERT_THAT(tspanNode, Ne(std::nullopt));

    // Insert before first text child -> XAB.
    textNode->insertBefore(*tspanNode, *firstData);
    SVGDocument freshXab = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="140" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16"><tspan id="x">X</tspan>AB</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshXab)).generated);

    // Move within same parent to between A and B -> AXB.
    textNode->insertBefore(*tspanNode, *cdataB);
    SVGDocument freshAxb = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="140" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan>B</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAxb)).generated);

    // Move within same parent to after last text child -> ABX.
    textNode->appendChild(*tspanNode);
    SVGDocument freshAbx = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="140" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">AB<tspan id="x">X</tspan></text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAbx)).generated);

    // Remove and re-insert between A and B -> AB then AXB.
    tspanNode->remove();
    SVGDocument freshAb =
        parseFullSize(R"(<svg xmlns="http://www.w3.org/2000/svg" width="140" height="40">)"
                      R"(<defs></defs>)"
                      R"(<text id="t" x="4" y="24" font-size="16">AB</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(doc).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAb)).generated);

    textNode->insertBefore(*tspanNode, *cdataB);
    SVGDocument freshAxb2 = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="140" height="40">)"
        R"(<defs></defs>)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan>B</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAxb2)).generated);
  }

  // 5. <tspan> and <textPath> as parents, with inserted child <tspan> having its own text children.
  {
    SVGDocument doc = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="180" height="60">)"
        R"(<defs><path id="p" d="M 4 45 L 176 45"/>)"
        R"(<tspan id="x1"></tspan><tspan id="x2"></tspan></defs>)"
        R"(<text x="4" y="20" font-size="14"><tspan id="ts">A<![CDATA[B]]></tspan></text>)"
        R"(<text font-size="14"><textPath id="tp" href="#p">C<![CDATA[D]]></textPath></text>)"
        R"(</svg>)");
    xml::XMLDocument xmlDoc = doc.xmlDocument();

    auto parentTspanNode = xml::XMLNode::TryCast(doc.querySelector("#ts").value().entityHandle());
    auto inner1Node = xml::XMLNode::TryCast(doc.querySelector("#x1").value().entityHandle());
    ASSERT_THAT(parentTspanNode, Ne(std::nullopt));
    ASSERT_THAT(inner1Node, Ne(std::nullopt));
    inner1Node->appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "X"));
    inner1Node->appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "Y"));
    parentTspanNode->insertBefore(*inner1Node, *parentTspanNode->lastChild());

    auto parentTextPathNode =
        xml::XMLNode::TryCast(doc.querySelector("#tp").value().entityHandle());
    auto inner2Node = xml::XMLNode::TryCast(doc.querySelector("#x2").value().entityHandle());
    ASSERT_THAT(parentTextPathNode, Ne(std::nullopt));
    ASSERT_THAT(inner2Node, Ne(std::nullopt));
    inner2Node->appendChild(xml::XMLNode::CreateDataNode(xmlDoc, "Z"));
    parentTextPathNode->insertBefore(*inner2Node, *parentTextPathNode->lastChild());

    SVGDocument fresh = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="180" height="60">)"
        R"(<defs><path id="p" d="M 4 45 L 176 45"/></defs>)"
        R"(<text x="4" y="20" font-size="14"><tspan id="ts">A<tspan id="x1">XY</tspan>B</tspan></text>)"
        R"(<text font-size="14"><textPath id="tp" href="#p">C<tspan id="x2">Z</tspan>D</textPath></text>)"
        R"(</svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
              RendererTestUtils::renderToAsciiImage(std::move(fresh)).generated);
  }

  // 6. A refused hierarchy cycle and an over-limit text edit leave the existing text chunks and
  // rendered order untouched.
  {
    SVGDocument doc = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan><![CDATA[B]]></text></svg>)");
    auto text = doc.querySelector("#t").value().cast<SVGTextElement>();
    auto tspan = doc.querySelector("#x").value();
    // Inserting an ancestor into its descendant is refused with HierarchyRequestError and must not
    // alter chunks.
    EXPECT_THAT(tspan.insertBefore(text, std::nullopt),
                IsDomError(DomErrorType::HierarchyRequestError));

    // An over-limit source edit inside the text content between A and <tspan> is refused and
    // leaves existing chunks and rendering intact.
    {
      constexpr std::string_view kLimitedSource =
          R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
          R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan><![CDATA[B]]></text></svg>)";
      const std::size_t insertAt = kLimitedSource.find("<tspan");
      ASSERT_NE(insertAt, std::string_view::npos);
      ParseWarningSink sink = ParseWarningSink::Disabled();
      source::SourceView::Options viewOpts;
      viewOpts.maximumSourceSize = 512;
      viewOpts.parseOptions.maximumInputSize = 512;
      auto limited = source::SourceView::Open(kLimitedSource, sink, viewOpts);
      ASSERT_FALSE(limited.hasError());
      source::SourceView limitedView = std::move(limited.result());
      SVGDocument& limitedDoc = limitedView.document();
      limitedDoc.setCanvasSize(180, 60);
      const std::string huge(600, 'z');
      const source::SourceEditResult overLimit = limitedView.applyEdit(source::SourceEdit{
          .start = insertAt,
          .end = insertAt,
          .replacement = huge,
      });
      EXPECT_FALSE(overLimit.accepted);
      EXPECT_TRUE(overLimit.limitExceeded);

      auto freshAxbLimited = parser::SVGParser::ParseSVG(
          R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
          R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan>B</text></svg>)",
          sink, viewOpts.parseOptions);
      ASSERT_FALSE(freshAxbLimited.hasError());
      SVGDocument freshAxbLimitedDoc = std::move(freshAxbLimited.result());
      freshAxbLimitedDoc.setCanvasSize(180, 60);
      EXPECT_EQ(RendererTestUtils::renderToAsciiImage(SVGDocument(limitedDoc)).generated,
                RendererTestUtils::renderToAsciiImage(std::move(freshAxbLimitedDoc)).generated);
    }

    SVGDocument freshAxb = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40">)"
        R"(<text id="t" x="4" y="24" font-size="16">A<tspan id="x">X</tspan>B</text></svg>)");
    EXPECT_EQ(RendererTestUtils::renderToAsciiImage(std::move(doc)).generated,
              RendererTestUtils::renderToAsciiImage(std::move(freshAxb)).generated);
  }

  // 7. Appending 500 <tspan> elements into one long <text> preserves DOM order.
  {
    const std::string longPrefix(4096, 'a');
    SVGDocument doc = parseFullSize(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="40"><text id="t">)" +
        longPrefix + R"(</text></svg>)");
    auto text = doc.querySelector("#t").value().cast<SVGTextElement>();
    for (int i = 0; i < 500; ++i) {
      auto tspan = SVGTSpanElement::Create(doc);
      tspan.setTextContent("z");
      text.appendChild(tspan);
    }
    EXPECT_EQ(text.textContent().size(), longPrefix.size() + 500u);
    EXPECT_EQ(text.textContent().str().substr(0, 4), "aaaa");
    EXPECT_EQ(text.textContent().str().substr(longPrefix.size(), 4), "zzzz");
  }
}

namespace {

/// The bytes that the texts of \p document reserve.
std::size_t BytesOfTexts(SVGDocument& document) {
  return document.registry()
      .ctx()
      .get<components::ParsedPayloadResourceBudget>()
      .securityStats()
      .projectedTextBytes;
}

RcString TextInUse(const SVGElement& element) {
  return element.entityHandle().get<components::TextComponent>().text;
}

SVGTSpanElement NewSpan(SVGDocument& document) {
  SVGTSpanElement span = SVGTSpanElement::Create(document);
  EXPECT_THAT(span.setTextContent("b"), Succeeds());
  return span;
}

std::string TextWithSpans(std::string_view text, int spans) {
  std::string result = "<text id=\"t\">" + std::string(text);
  for (int i = 0; i < spans; ++i) {
    result += "<tspan>b</tspan>";
  }
  return result + "</text>";
}

}  // namespace

/// Without a source view too, a text with too many parts has no text of its own, and gets it back
/// with fewer parts.
TEST(SVGTextElementBudgetTests, ChildrenCountAgainstTheLimit) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document = instantiateSubtree(TextWithSpans("word", 2), options);
  SVGElement text = document.querySelector("#t").value();
  const auto expectSameAsParsed = [&](int spans) {
    SCOPED_TRACE(testing::Message() << spans << " children");
    SVGDocument parsed = instantiateSubtree(TextWithSpans("word", spans), options);
    EXPECT_THAT(BytesOfTexts(document), Eq(BytesOfTexts(parsed)));
    EXPECT_THAT(TextInUse(text), Eq(TextInUse(parsed.querySelector("#t").value())));
  };
  for (int spans = 3; spans <= 6; ++spans) {
    EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
    expectSameAsParsed(spans);
  }
  for (int spans = 5; spans >= 1; --spans) {
    text.lastChild()->remove();
    expectSameAsParsed(spans);
  }
}

namespace {

/// The direct text of \p element before, between and after its child elements.
std::vector<std::string> DirectTextPieces(const SVGElement& element) {
  const auto& text = element.entityHandle().get<components::TextComponent>();
  std::vector<std::string> pieces;
  std::size_t begin = 0;
  components::ForAllChildrenSplittingText(element.entityHandle(), [&](EntityHandle child) {
    const std::size_t end = components::FirstChunkAfterChild(text, child, begin);
    pieces.emplace_back(components::JoinTextChunks(text, begin, end).str());
    begin = end;
  });
  pieces.emplace_back(components::JoinTextChunks(text, begin, text.textChunks.size()).str());
  return pieces;
}

/// The bytes that the text of \p element reserves, without those of its children.
std::size_t BytesOfText(const SVGElement& element) {
  return element.entityHandle()
      .registry()
      ->ctx()
      .get<components::ParsedPayloadResourceBudget>()
      .reservedBytes(element.entityHandle().entity(),
                     components::ParsedPayloadResourceBudget::Category::ProjectedText);
}

/// Compare the text of \p element with that of a parsed `<text>` with \p content.
void ExpectSameTextAsParsed(const SVGElement& element, std::string_view content,
                            const parser::SVGParser::Options& options) {
  SCOPED_TRACE(content);
  SVGDocument parsed = instantiateSubtree(
      "<text id=\"t\" xmlns:x=\"urn:x\">" + std::string(content) + "</text>", options);
  const SVGElement parsedText = parsed.querySelector("#t").value();
  EXPECT_THAT(TextInUse(element), Eq(TextInUse(parsedText)));
  EXPECT_THAT(DirectTextPieces(element), Eq(DirectTextPieces(parsedText)));
  EXPECT_THAT(BytesOfText(element), Eq(BytesOfText(parsedText)));
}

}  // namespace

/// Texts, moved children and replaced children also count, and each text keeps its place.
TEST(SVGTextElementBudgetTests, EveryKindOfChangeCountsAgainstTheLimit) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document =
      instantiateSubtree(R"(<text id="t" xmlns:x="urn:x"><a/><tspan id="b">b</tspan>)"
                         R"(<a id="c"/><a id="d"/><a id="e"/></text>)"
                         R"(<text id="o"/>)",
                         options);
  xml::XMLDocument tree = document.xmlDocument();
  const auto node = [&](std::string_view selector) {
    return xml::XMLNode::TryCast(document.querySelector(selector)->entityHandle()).value();
  };
  const auto expectSameAsParsed = [&](std::string_view content) {
    ExpectSameTextAsParsed(document.querySelector("#t").value(), content, options);
  };

  EXPECT_THAT(
      node("#t").replaceChild(xml::XMLNode::CreateElementNode(tree, "tspan"), node("#t > a")),
      Succeeds());
  expectSameAsParsed("<tspan/><tspan>b</tspan><a/><a/><a/>");
  EXPECT_THAT(node("#t").insertBefore(xml::XMLNode::CreateDataNode(tree, "x"), node("#c")),
              Succeeds());
  expectSameAsParsed("<tspan/><tspan>b</tspan>x<a/><a/><a/>");
  EXPECT_THAT(node("#t").replaceChild(node("#e"), node("#d")), Succeeds());
  expectSameAsParsed("<tspan/><tspan>b</tspan>x<a/><a/>");
  EXPECT_THAT(node("#t").replaceChild(node("#e"), node("#c")), Succeeds());
  expectSameAsParsed("<tspan/><tspan>b</tspan>x<a/>");
  EXPECT_THAT(TextInUse(document.querySelector("#t").value()), Eq("x"));
  EXPECT_THAT(node("#o").appendChild(node("#b")), Succeeds());
  expectSameAsParsed("<tspan/>x<a/>");
  EXPECT_THAT(node("#t").appendChild(node("#b")), Succeeds());
  expectSameAsParsed("<tspan/>x<a/><tspan>b</tspan>");
  EXPECT_THAT(node("#t").appendChild(xml::XMLNode::CreateDataNode(tree, "y")), Succeeds());
  expectSameAsParsed("<tspan/>x<a/><tspan>b</tspan>y");
  EXPECT_THAT(node("#o").appendChild(node("#e")), Succeeds());
  expectSameAsParsed("<tspan/>x<tspan>b</tspan>y");

  EXPECT_THAT(node("#t").appendChild(xml::XMLNode::CreateCommentNode(tree, "c")), Succeeds());
  expectSameAsParsed("<tspan/>x<tspan>b</tspan>y<!--c-->");
  EXPECT_THAT(node("#t").appendChild(xml::XMLNode::CreateProcessingInstructionNode(tree, "p", "d")),
              Succeeds());
  expectSameAsParsed("<tspan/>x<tspan>b</tspan>y<!--c--><?p d?>");
  EXPECT_THAT(TextInUse(document.querySelector("#t").value()), Eq("xy"));
  EXPECT_THAT(node("#t").appendChild(
                  xml::XMLNode::CreateElementNode(tree, xml::XMLQualifiedNameRef("x", "foreign"))),
              Succeeds());
  expectSameAsParsed("<tspan/>x<tspan>b</tspan>y<!--c--><?p d?><x:foreign/>");
  EXPECT_THAT(TextInUse(document.querySelector("#t").value()), Eq(""));
}

/// Text added to a new element also counts, both when it is the part too many and later.
TEST(SVGTextElementBudgetTests, AddedTextOfANewElementCountsAgainstTheLimit) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document = instantiateSubtree("<g/>", options);
  SVGTextElement text = SVGTextElement::Create(document);
  const auto expectSameAsParsed = [&](std::string_view content) {
    ExpectSameTextAsParsed(text, content, options);
  };

  text.appendText("a");
  EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
  text.appendText("b");
  EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
  expectSameAsParsed("a<tspan>b</tspan>b<tspan>b</tspan>");
  text.appendText("c");
  expectSameAsParsed("a<tspan>b</tspan>b<tspan>b</tspan>c");
  EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
  text.appendText("d");
  expectSameAsParsed("a<tspan>b</tspan>b<tspan>b</tspan>c<tspan>b</tspan>d");
  EXPECT_THAT(TextInUse(text), Eq(""));

  text.firstChild()->remove();
  text.firstChild()->remove();
  text.firstChild()->remove();
  EXPECT_THAT(TextInUse(text), Eq("abcd"));
}

/// A text that moved away through its node does not count for the element that it left.
TEST(SVGTextElementBudgetTests, MovedTextOfANewElementDoesNotCountAgainstTheLimit) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document = instantiateSubtree(R"(<g/><text><tspan id="s"/></text>)", options);
  SVGTextElement text = SVGTextElement::Create(document);
  text.appendText("a");
  EXPECT_THAT(text.appendChild(document.querySelector("#s").value()), Succeeds());
  text.appendText("b");
  const SVGElement lastSpan = NewSpan(document);
  EXPECT_THAT(text.appendChild(lastSpan), Succeeds());

  const xml::XMLNode firstSpanNode =
      xml::XMLNode::TryCast(text.firstChild()->entityHandle()).value();
  EXPECT_THAT(xml::XMLNode::TryCast(document.querySelector("g")->entityHandle())
                  ->appendChild(firstSpanNode.previousSibling().value()),
              Succeeds());
  text.appendText("c");
  EXPECT_THAT(TextInUse(text).str(), testing::EndsWith("c"));
}

/// A copy of a text with too many parts gets its own text back, whatever happens to the original.
TEST(SVGTextElementBudgetTests, CopyCountsItsOwnChildrenAgainstTheLimit) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document = instantiateSubtree(TextWithSpans("word", 6), options);
  SVGElement text = document.querySelector("#t").value();
  text.lastChild()->remove();
  SVGElement copy = text.cloneNode(/*deep=*/true);
  text.lastChild()->remove();
  text.lastChild()->remove();
  EXPECT_THAT(TextInUse(text), Eq("word"));
  EXPECT_THAT(TextInUse(copy), Eq(""));
  copy.lastChild()->remove();
  EXPECT_THAT(TextInUse(copy), Eq(""));
  copy.lastChild()->remove();
  EXPECT_THAT(TextInUse(copy), Eq("word"));
  EXPECT_THAT(BytesOfText(copy), Eq(BytesOfText(text)));
}

/// A copy that has too many parts because of its texts uses none of them, nor text added later.
TEST(SVGTextElementBudgetTests, CopyWithTooManyTextsUsesNoText) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document =
      instantiateSubtree(R"(<text id="t">a<tspan/>b<tspan/>c<tspan/>d</text>)", options);
  SVGTextElement copy =
      document.querySelector("#t")->cloneNode(/*deep=*/true).cast<SVGTextElement>();
  ExpectSameTextAsParsed(copy, "a<tspan/>b<tspan/>c<tspan/>d", options);
  copy.appendText("x");
  ExpectSameTextAsParsed(copy, "a<tspan/>b<tspan/>c<tspan/>dx", options);
  EXPECT_THAT(document.svgElement().appendChild(copy), Succeeds());
  ExpectSameTextAsParsed(copy, "a<tspan/>b<tspan/>c<tspan/>dx", options);

  copy.firstChild()->remove();
  copy.firstChild()->remove();
  copy.firstChild()->remove();
  EXPECT_THAT(TextInUse(copy), Eq(""));
  xml::XMLNode::TryCast(copy.entityHandle())->firstChild()->remove();
  EXPECT_THAT(TextInUse(copy), Eq("bcdx"));
}

/// Text added to a copy comes after its last child, also if the copy had too many child elements.
TEST(SVGTextElementBudgetTests, CopyWithTooManyElementsKeepsTheOrder) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document = instantiateSubtree(
      R"(<text id="t"><tspan/><tspan/><tspan/><tspan/><tspan/><tspan/></text>)", options);
  SVGElement text = document.querySelector("#t").value();
  text.lastChild()->remove();
  for (const bool isInserted : {false, true}) {
    SCOPED_TRACE(isInserted ? "inserted" : "not inserted");
    SVGTextElement copy = text.cloneNode(/*deep=*/true).cast<SVGTextElement>();
    if (isInserted) {
      EXPECT_THAT(document.svgElement().appendChild(copy), Succeeds());
    }
    ExpectSameTextAsParsed(copy, "<tspan/><tspan/><tspan/><tspan/><tspan/>", options);
    copy.lastChild()->remove();
    copy.lastChild()->remove();
    copy.appendText("x");
    ExpectSameTextAsParsed(copy, "<tspan/><tspan/><tspan/>x", options);
  }
}

/// Empty text nodes, which a copy leaves out, do not count for it.
TEST(SVGTextElementBudgetTests, CopyWithFewerPartsHasText) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 4;
  SVGDocument document = instantiateSubtree(R"(<text id="t">a<tspan/>b<tspan/></text>)", options);
  const SVGElement text = document.querySelector("#t").value();
  xml::XMLDocument tree = document.xmlDocument();
  EXPECT_THAT(xml::XMLNode::TryCast(text.entityHandle())
                  ->appendChild(xml::XMLNode::CreateDataNode(tree, "")),
              Succeeds());
  EXPECT_THAT(TextInUse(text), Eq(""));
  ExpectSameTextAsParsed(text.cloneNode(/*deep=*/true), "a<tspan/>b<tspan/>", options);
}

/// The number of children does not change the cost of an edit of one child, also while the text has
/// too many parts, and when it gets them or loses them.
TEST(SVGTextElementBudgetTests, Issue3412_ReadsEachChildAFewTimesNearTheLimit) {
  for (const int count : {100, 400}) {
    for (const int limit : {20, count, count + count / 2}) {
      SCOPED_TRACE(testing::Message() << count << " children, limit " << limit);
      parser::SVGParser::Options options;
      options.maximumContentProjectionChunks = static_cast<std::size_t>(limit);
      SVGDocument document = instantiateSubtree(TextWithSpans("word", count), options);
      SVGElement text = document.querySelector("#t").value();
      const auto& mutations =
          document.registry().ctx().get<donner::components::TreeMutationContext>();
      const std::uint64_t readBefore = mutations.textSiblingsRead;
      for (int i = 0; i < count; ++i) {
        EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
      }
      for (int i = 0; i < 2 * count; ++i) {
        text.firstChild()->remove();
      }
      EXPECT_THAT(mutations.textSiblingsRead - readBefore,
                  testing::Le(static_cast<std::uint64_t>(15 * count)));
      EXPECT_THAT(TextInUse(text), Eq("word"));
    }
  }
}

/// The parameter is the text of an element that code creates.
class CreatedTextBudgetTest : public testing::TestWithParam<std::string_view> {};

TEST_P(CreatedTextBudgetTest, ChildrenCountAsInAParsedText) {
  SVGDocument document = instantiateSubtree("<g/>");
  SVGTextElement text = SVGTextElement::Create(document);
  EXPECT_THAT(text.setTextContent(GetParam()), Succeeds());
  EXPECT_THAT(document.svgElement().appendChild(text), Succeeds());
  const auto expectSameAsParsed = [&](int spans) {
    SCOPED_TRACE(testing::Message() << spans << " children");
    SVGDocument parsed = instantiateSubtree(TextWithSpans(GetParam(), spans));
    EXPECT_THAT(BytesOfTexts(document), Eq(BytesOfTexts(parsed)));
    EXPECT_THAT(TextInUse(text), Eq(GetParam()));
  };
  expectSameAsParsed(0);
  for (int spans = 1; spans <= 3; ++spans) {
    EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
    expectSameAsParsed(spans);
  }
  for (int spans = 2; spans >= 0; --spans) {
    text.lastChild()->remove();
    expectSameAsParsed(spans);
  }
}

/// The same for text that is added in parts, and for a copy.
TEST_P(CreatedTextBudgetTest, AddedAndCopiedTextCountsAsInAParsedText) {
  const std::string added(64, 'c');
  const std::string source = "<text id=\"t\">" + std::string(GetParam()) + "<tspan>b</tspan>" +
                             added + "<tspan>b</tspan></text>";
  SVGDocument document = instantiateSubtree("<g/>");
  SVGTextElement text = SVGTextElement::Create(document);
  EXPECT_THAT(text.setTextContent(GetParam()), Succeeds());
  EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
  text.appendText(added);
  EXPECT_THAT(text.appendChild(NewSpan(document)), Succeeds());
  EXPECT_THAT(document.svgElement().appendChild(text), Succeeds());

  SVGDocument parsed = instantiateSubtree(source);
  EXPECT_THAT(BytesOfTexts(document), Eq(BytesOfTexts(parsed)));

  SVGElement copy = text.cloneNode(true);
  EXPECT_THAT(document.svgElement().appendChild(copy), Succeeds());
  EXPECT_THAT(copy.appendChild(NewSpan(document)), Succeeds());
  copy.lastChild()->remove();
  EXPECT_THAT(TextInUse(copy), Eq(TextInUse(text)));
  EXPECT_THAT(BytesOfTexts(document), Eq(2 * BytesOfTexts(parsed)));
}

INSTANTIATE_TEST_SUITE_P(SVGTextElement, CreatedTextBudgetTest, testing::Values("", "word"),
                         [](const auto& info) { return info.param.empty() ? "NoText" : "Text"; });

namespace {

/// Start positions of the characters of the text `#t` in \p content, which may use the path `#p`,
/// under the style sheet \p rules.
std::vector<Vector2d> CharacterStarts(std::string_view rules, std::string_view content) {
  SVGDocument document = instantiateSubtree(
      "<style>" + std::string(rules) +
      "</style><path id='p' d='M60 100H400' fill='none'/><g font-family='fallback-font'>" +
      std::string(content) + "</g>");
  const auto text = document.querySelector("#t")->cast<SVGTextElement>();
  std::vector<Vector2d> starts;
  for (long index = 0; index < text.getNumberOfChars(); ++index) {
    starts.push_back(ValueOrTestFailure(text.getStartPositionOfChar(index)));
  }
  return starts;
}

/// Distances between the successive lines of horizontal text whose characters start at \p starts.
std::vector<double> LineDistances(const std::vector<Vector2d>& starts) {
  std::vector<double> distances;
  for (size_t index = 1; index < starts.size(); ++index) {
    if (const double distance = starts[index].y - starts[index - 1].y; distance > 1.0) {
      distances.push_back(distance);
    }
  }
  return distances;
}

MATCHER(IsNearPosition, "") {
  const auto& [actual, expected] = arg;
  return testing::ExplainMatchResult(Vector2Near(expected.x, expected.y), actual, result_listener);
}

struct PseudoColorCase {
  std::string_view name;
  std::string_view content;

  friend std::ostream& operator<<(std::ostream& os, const PseudoColorCase& value) {
    return os << value.name;
  }
};

class PseudoColorLayoutTest : public testing::TestWithParam<PseudoColorCase> {};

}  // namespace

// A color does not change the size of any box, so it moves neither the characters nor the lines.
TEST_P(PseudoColorLayoutTest, ColorRulesMoveNothing) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const std::vector<Vector2d> expected = CharacterStarts("", GetParam().content);
  ASSERT_THAT(expected, testing::SizeIs(testing::Gt(4u)));
  for (const std::string_view rules :
       {"#t::first-line { fill: red; }", "#t::first-letter { fill: red; }",
        "#t::first-line { fill: red; } #t::first-letter { fill: blue; }"}) {
    SCOPED_TRACE(rules);
    EXPECT_THAT(CharacterStarts(rules, GetParam().content),
                testing::Pointwise(IsNearPosition(), expected));
  }
}

INSTANTIATE_TEST_SUITE_P(
    SpanStructures, PseudoColorLayoutTest,
    testing::Values(
        PseudoColorCase{"OnlyDirectText",
                        "<text id='t' y='50' style='font-size:20px;line-height:1.5;"
                        "inline-size:100px'>several words that wrap onto lines</text>"},
        PseudoColorCase{"OnlySmallerTspan",
                        "<text id='t' y='50' style='font-size:40px;line-height:1.2;"
                        "inline-size:100px'><tspan font-size='10'>several words that wrap onto a "
                        "few lines</tspan></text>"},
        PseudoColorCase{"OnlySmallerTspanWithNormalLineHeight",
                        "<text id='t' y='50' style='font-size:40px;inline-size:100px'>"
                        "<tspan font-size='10'>several words that wrap onto a few lines</tspan>"
                        "</text>"},
        PseudoColorCase{"LargerTspanFirst",
                        "<text id='t' y='50' style='font-size:10px;inline-size:100px'>"
                        "<tspan font-size='30'>big</tspan> words that wrap onto a few lines"
                        "</text>"},
        PseudoColorCase{"LargerTspanLater",
                        "<text id='t' y='50' style='font-size:10px;inline-size:100px'>"
                        "no <tspan font-size='30'>big</tspan> words that wrap onto a few lines"
                        "</text>"},
        PseudoColorCase{"NestedTspans",
                        "<text id='t' y='50' style='font-size:30px;inline-size:100px'>"
                        "<tspan font-size='10'>some <tspan font-size='20'>nested</tspan> words "
                        "that wrap</tspan></text>"},
        PseudoColorCase{"TspanWithItsOwnLineHeight",
                        "<text id='t' y='50' style='font-size:10px;line-height:20px;"
                        "inline-size:100px'><tspan style='line-height:70px'>several words that "
                        "wrap onto lines</tspan></text>"},
        PseudoColorCase{"BoldText",
                        "<text id='t' y='50' style='font-size:20px;font-weight:bold;"
                        "inline-size:100px'>several words that wrap onto lines</text>"},
        PseudoColorCase{"AdjustedFontSize",
                        "<text id='t' y='50' style='font-size:20px;font-size-adjust:0.9;"
                        "inline-size:100px'>several words that wrap onto lines</text>"},
        PseudoColorCase{"LineAlignedTspan",
                        "<text id='t' y='50' style='font-size:20px;font-weight:bold;"
                        "inline-size:100px'><tspan style='font-size:10px;vertical-align:top'>"
                        "several words that wrap onto a few lines</tspan></text>"},
        PseudoColorCase{"LineAlignedTspanInAdjustedFontSize",
                        "<text id='t' y='50' style='font-size:20px;font-size-adjust:0.9;"
                        "inline-size:100px'><tspan style='font-size:10px;font-size-adjust:none;"
                        "vertical-align:top'>several words that wrap onto a few lines</tspan>"
                        "</text>"},
        PseudoColorCase{"RightToLeftTextInAdjustedFontSize",
                        "<text id='t' x='200' y='50' style='font-size:20px;font-size-adjust:0.9;"
                        "inline-size:100px;direction:rtl'>several words that wrap onto lines"
                        "</text>"},
        PseudoColorCase{"PreservedLineFeeds",
                        "<text id='t' y='50' style='font-size:30px;white-space:pre'>"
                        "<tspan font-size='10'>one&#10;two&#10;three</tspan></text>"},
        PseudoColorCase{"TextAfterAPath",
                        "<text id='t' y='50' style='font-size:30px;inline-size:100px'>"
                        "<tspan font-size='10'>ab</tspan><textPath href='#p'>cd</textPath>"
                        "<tspan font-size='10'>several words that wrap onto a few lines</tspan>"
                        "</text>"},
        PseudoColorCase{"TextBetweenAndAfterPaths",
                        "<text id='t' y='50' style='font-size:30px;inline-size:100px'>"
                        "<tspan font-size='10'>ab</tspan><textPath href='#p'>cd</textPath>"
                        "<tspan font-size='10'>ef</tspan><textPath href='#p'>gh</textPath>"
                        "<tspan font-size='10'>several words that wrap onto a few lines</tspan>"
                        "</text>"},
        PseudoColorCase{"VerticalText",
                        "<text id='t' x='200' style='font-size:30px;inline-size:100px;"
                        "writing-mode:vertical-rl'><tspan font-size='10'>several words that wrap "
                        "onto a few lines</tspan></text>"}),
    [](const testing::TestParamInfo<PseudoColorCase>& info) {
      return std::string(info.param.name);
    });

// The box of the text element is on every line, also if all text is in smaller tspans.
// SPEC: CSS Pseudo-Elements 4 section 2.1.2: `line-height` on `::first-line` inherits to the root
// inline box of the first line. CSS Inline 3 section 5.1: that box sets the least line height.
TEST(SVGTextElementPublicApiTests, FirstLineIsAtLeastAsTallAsTheTextElementsBoxOnIt) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto secondLineDistance = [](std::string_view rules, std::string_view lineHeight) {
    const std::vector<double> distances = LineDistances(CharacterStarts(
        rules, "<text id='t' y='50' style='font-size:40px;inline-size:100px;line-height:" +
                   std::string(lineHeight) +
                   "'><tspan font-size='10'>several words that wrap onto a few lines</tspan>"
                   "</text>"));
    EXPECT_THAT(distances, testing::Not(testing::IsEmpty())) << "the text wraps";
    return distances.empty() ? 0.0 : distances.front();
  };

  ASSERT_THAT(secondLineDistance("", "1.2"), testing::DoubleNear(48.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { fill: red; }", "1.2"),
              testing::DoubleNear(48.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { line-height: 60px; }", "1.2"),
              testing::DoubleNear(60.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { line-height: 20px; }", "1.2"),
              testing::DoubleNear(20.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { font-size: 80px; }", "1.2"),
              testing::DoubleNear(96.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { font-size: 20px; }", "1.2"),
              testing::DoubleNear(24.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { line-height: normal; }", "100px"),
              testing::DoubleNear(secondLineDistance("", "normal"), 1e-3));

  // The box of `::first-letter` can make the line taller, but not less tall than the root's box.
  EXPECT_THAT(secondLineDistance("#t::first-letter { font-size: 80px; }", "1.2"),
              testing::DoubleNear(96.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-letter { line-height: 70px; }", "1.2"),
              testing::DoubleNear(70.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-letter { font-size: 5px; }", "1.2"),
              testing::DoubleNear(48.0, 1e-3));
  EXPECT_THAT(secondLineDistance("#t::first-line { line-height: 60px; } "
                                 "#t::first-letter { line-height: 10px; }",
                                 "1.2"),
              testing::DoubleNear(60.0, 1e-3));
}

TEST(SVGTextElementPublicApiTests, FirstLineOfRightToLeftTextHasTheHeightOfTheTextElementsBox) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto lineDistances = [](std::string_view rules) {
    std::vector<Vector2d> starts = CharacterStarts(
        rules,
        "<text id='t' x='200' y='50' style='font-size:40px;inline-size:100px;line-height:1.2;"
        "direction:rtl'><tspan font-size='10'>\u05d0\u05d1\u05d2 \u05d3\u05d4\u05d5 "
        "\u05d6\u05d7\u05d8 \u05d9\u05db\u05dc \u05de\u05e0\u05e1 \u05e2\u05e4\u05e6 "
        "\u05e7\u05e8\u05e9 \u05d0\u05d1\u05d2 \u05d3\u05d4\u05d5 "
        "\u05d6\u05d7\u05d8</tspan></text>");
    // Only the distances of the lines matter here, not which characters are on them.
    std::sort(starts.begin(), starts.end(),
              [](const Vector2d& a, const Vector2d& b) { return a.y < b.y; });
    return LineDistances(starts);
  };
  const auto startsWith = [](double first) {
    return testing::AllOf(testing::Not(testing::IsEmpty()),
                          testing::ResultOf([](const auto& distances) { return distances.front(); },
                                            testing::DoubleNear(first, 1e-3)));
  };

  ASSERT_THAT(lineDistances(""), startsWith(48.0));
  EXPECT_THAT(lineDistances("#t::first-line { fill: red; }"), startsWith(48.0));
  EXPECT_THAT(lineDistances("#t::first-letter { fill: red; }"), startsWith(48.0));
  EXPECT_THAT(lineDistances("#t::first-line { line-height: 60px; }"), startsWith(60.0));
}

// SPEC: SVG 2 section 11.5 lays out a text as if its `textPath` children were inline elements, so
// text before a path, on it and after it is on one line until a line break.
TEST(SVGTextElementPublicApiTests, FirstLineEndsAtTheFirstBreakAlsoAfterATextPath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent =
      "<text id='t' y='50' style='font-size:10px;line-height:20px;inline-size:100px'>"
      "ab<textPath href='#p'>cd</textPath>several words that wrap onto some more lines</text>";
  const std::vector<Vector2d> plain = CharacterStarts("", kContent);
  ASSERT_THAT(plain, testing::SizeIs(testing::Gt(10u)));
  const size_t last = plain.size() - 1;

  const std::vector<Vector2d> spaced =
      CharacterStarts("#t::first-line { letter-spacing: 5px; }", kContent);
  ASSERT_THAT(spaced, testing::SizeIs(plain.size()));
  EXPECT_THAT(spaced[1].x - spaced[0].x, testing::DoubleNear(plain[1].x - plain[0].x + 5.0, 1e-3))
      << "text before the path is on the first line";
  EXPECT_THAT(spaced[5].x - spaced[4].x, testing::DoubleNear(plain[5].x - plain[4].x + 5.0, 1e-3))
      << "text after the path continues the first line";
  EXPECT_THAT(spaced[last].x - spaced[last - 1].x,
              testing::DoubleNear(plain[last].x - plain[last - 1].x, 1e-3))
      << "the last line is not the first line";

  // The first distance is from the text element to the path.
  const std::vector<double> distances =
      LineDistances(CharacterStarts("#t::first-line { line-height: 60px; }", kContent));
  ASSERT_THAT(distances, testing::SizeIs(testing::Ge(3u)));
  EXPECT_THAT(distances[1], testing::DoubleNear(60.0, 1e-3));
  EXPECT_THAT(distances[2], testing::DoubleNear(20.0, 1e-3));
}

TEST(SVGTextElementPublicApiTests, FirstLineContinuesAfterTwoTextPaths) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent =
      "<text id='t' y='50' style='font-size:10px;line-height:20px;inline-size:100px'>"
      "ab<textPath href='#p'>cd</textPath>ef<textPath href='#p'>gh</textPath>"
      "several words that wrap onto some more lines</text>";
  const std::vector<Vector2d> plain = CharacterStarts("", kContent);
  ASSERT_THAT(plain, testing::SizeIs(testing::Gt(10u)));
  const std::vector<Vector2d> spaced =
      CharacterStarts("#t::first-line { letter-spacing: 5px; }", kContent);
  ASSERT_THAT(spaced, testing::SizeIs(plain.size()));

  const auto addedSpacing = [&](size_t index) {
    return (spaced[index + 1].x - spaced[index].x) - (plain[index + 1].x - plain[index].x);
  };
  EXPECT_THAT(addedSpacing(0), testing::DoubleNear(5.0, 1e-3)) << "before the paths";
  EXPECT_THAT(addedSpacing(4), testing::DoubleNear(5.0, 1e-3)) << "between the paths";
  EXPECT_THAT(addedSpacing(8), testing::DoubleNear(5.0, 1e-3)) << "after the paths";
  EXPECT_THAT(addedSpacing(plain.size() - 2), testing::DoubleNear(0.0, 1e-3))
      << "the last line is not the first line";

  // The first distance is from the text element to the paths.
  const std::vector<double> distances =
      LineDistances(CharacterStarts("#t::first-line { line-height: 60px; }", kContent));
  ASSERT_THAT(distances, testing::SizeIs(testing::Ge(3u)));
  EXPECT_THAT(distances[1], testing::DoubleNear(60.0, 1e-3));
  EXPECT_THAT(distances[2], testing::DoubleNear(20.0, 1e-3));
}

TEST(SVGTextElementPublicApiTests, FirstLineThatEndsBeforeATextPathDoesNotContinueAfterIt) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kContent =
      "<text id='t' y='50' style='font-size:10px;line-height:20px;inline-size:100px'>"
      "several words that wrap onto <textPath href='#p'>cd</textPath>several words that wrap "
      "onto some more lines</text>";
  const std::vector<Vector2d> plain = CharacterStarts("", kContent);
  ASSERT_THAT(plain, testing::SizeIs(testing::Gt(35u)));
  const std::vector<Vector2d> spaced =
      CharacterStarts("#t::first-line { letter-spacing: 1px; line-height: 60px; }", kContent);
  ASSERT_THAT(spaced, testing::SizeIs(plain.size()));
  EXPECT_THAT(spaced[1].x - spaced[0].x, testing::DoubleNear(plain[1].x - plain[0].x + 1.0, 1e-3));
  EXPECT_THAT(spaced[32].x - spaced[31].x, testing::DoubleNear(plain[32].x - plain[31].x, 1e-3))
      << "text after the path is not on the first line";

  std::vector<double> distances = LineDistances(spaced);
  ASSERT_THAT(distances, testing::SizeIs(testing::Ge(2u)));
  EXPECT_THAT(distances.front(), testing::DoubleNear(60.0, 1e-3));
  distances.erase(distances.begin());
  EXPECT_THAT(distances, testing::Each(testing::DoubleNear(20.0, 1e-3)));
}

// Text after a path continues the first line, so `top` aligns it with the first line's box there.
// SPEC: SVG 2 section 11.5, "Position on path", moves the first character after a path to the end
// point of the path, also if it is shifted. Therefore a character on the baseline comes first, and
// the shift is that of the characters after it. Its font is small, so that only the box of the text
// element makes the line taller.
TEST(SVGTextElementPublicApiTests, LineAlignedTextAfterATextPathUsesTheFirstLineBox) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto topShift = [](std::string_view path, std::size_t alignedIndex) {
    const auto start = [&](std::string_view alignment) {
      const std::vector<Vector2d> starts = CharacterStarts(
          "#t::first-line { font-size: 40px; }",
          "<text id='t' y='50' style='font-size:10px;inline-size:100px'>ab" + std::string(path) +
              "<tspan style='font-size:10px'>x</tspan>"
              "<tspan style='font-size:10px;vertical-align:" +
              std::string(alignment) +
              "'>several words that wrap onto some more lines</tspan></text>");
      EXPECT_THAT(starts, testing::SizeIs(testing::Gt(alignedIndex)));
      return alignedIndex < starts.size() ? starts[alignedIndex].y - starts[alignedIndex - 1].y
                                          : 0.0;
    };
    return start("baseline") - start("top");
  };
  const double expected = topShift("", 3);
  ASSERT_THAT(expected, testing::Gt(10.0)) << "the box of the first line is taller";
  EXPECT_THAT(topShift("<textPath href='#p'>cd</textPath>", 5),
              testing::DoubleNear(expected, 1e-3));
}

TEST(SVGTextElementPublicApiTests, TspanLineHeightGrowsOnlyItsOwnLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto startPos = [](SVGDocument& document, std::string_view selector) {
    return ValueOrTestFailure(
        document.querySelector(selector)->cast<SVGTSpanElement>().getStartPositionOfChar(0));
  };
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="20" inline-size="40" style="line-height:20px"><tspan
        id="a">aaa</tspan> <tspan id="b" style="line-height:50px">bbb</tspan> <tspan
        id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startPos(document, "#b").y - startPos(document, "#a").y,
                testing::DoubleNear(20.0, 1e-4));
    EXPECT_THAT(startPos(document, "#c").y - startPos(document, "#b").y,
                testing::DoubleNear(50.0, 1e-4));
  }
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="20" inline-size="40" style="line-height:40px"><tspan
        id="a">aaa</tspan> <tspan id="b" style="line-height:15px">bbb</tspan> <tspan
        id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startPos(document, "#b").y - startPos(document, "#a").y,
                testing::DoubleNear(40.0, 1e-4));
    EXPECT_THAT(startPos(document, "#c").y - startPos(document, "#b").y,
                testing::DoubleNear(40.0, 1e-4));
  }
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="10" style="white-space:pre;line-height:20px"><tspan
        id="a">aaa</tspan>&#10;<tspan id="b" style="line-height:60px">bbb</tspan>&#10;<tspan
        id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startPos(document, "#b").y - startPos(document, "#a").y,
                testing::DoubleNear(20.0, 1e-4));
    EXPECT_THAT(startPos(document, "#c").y - startPos(document, "#b").y,
                testing::DoubleNear(60.0, 1e-4));
  }
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="20" inline-size="45"><tspan id="a">aaa</tspan> <tspan
        id="b" font-size="60">b</tspan> <tspan id="c">ccc</tspan></text>)svg");
    const double line0 = startPos(document, "#b").y - startPos(document, "#a").y;
    const double line1 = startPos(document, "#c").y - startPos(document, "#b").y;
    ASSERT_THAT(line0, testing::Gt(0.0));
    EXPECT_THAT(line1, testing::DoubleNear(line0 * 3.0, 0.5));
  }
}

TEST(SVGTextElementPublicApiTests, TspanLineHeightEdgeCases) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto startY = [](SVGDocument& document, std::string_view selector) {
    return ValueOrTestFailure(
               document.querySelector(selector)->cast<SVGTSpanElement>().getStartPositionOfChar(0))
        .y;
  };
  {
    // Empty line holding only a preserved newline inside a tall tspan grows to 60px.
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="10" style="white-space:pre;line-height:20px"><tspan
        id="a">aaa</tspan>&#10;<tspan style="line-height:60px">&#10;</tspan><tspan
        id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startY(document, "#c") - startY(document, "#a"), testing::DoubleNear(80.0, 1e-4));
  }
  {
    // line-height: 0 on a tspan does not shrink below the root; on root it yields to a tall tspan.
    SVGDocument smaller = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="20" inline-size="40" style="line-height:40px"><tspan
        id="a">aaa</tspan> <tspan id="b" style="line-height:0">bbb</tspan> <tspan
        id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startY(smaller, "#b") - startY(smaller, "#a"), testing::DoubleNear(40.0, 1e-4));
    EXPECT_THAT(startY(smaller, "#c") - startY(smaller, "#b"), testing::DoubleNear(40.0, 1e-4));

    SVGDocument taller = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="20" inline-size="40" style="line-height:0"><tspan
        id="a">aaa</tspan> <tspan id="b" style="line-height:30px">bbb</tspan> <tspan
        id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startY(taller, "#b") - startY(taller, "#a"), testing::DoubleNear(0.0, 1e-4));
    EXPECT_THAT(startY(taller, "#c") - startY(taller, "#b"), testing::DoubleNear(30.0, 1e-4));
  }
  {
    // Absolute y reset starts a new block whose lines do not inherit the tall first line height.
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="10" style="white-space:pre;line-height:10px"><tspan
        style="line-height:50px">ab</tspan>&#10;<tspan id="c" y="100">c</tspan>&#10;<tspan
        id="d">d</tspan></text>)svg");
    EXPECT_THAT(startY(document, "#c"), testing::DoubleNear(100.0, 1e-4));
    EXPECT_THAT(startY(document, "#d") - startY(document, "#c"), testing::DoubleNear(10.0, 1e-4));
  }
  {
    // A huge finite earlier line height must not swallow custom line offsets after a y reset.
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="10" y="20" font-size="10" style="white-space:pre;line-height:20px"><tspan
        style="line-height:1e20px">ab</tspan>&#10;<tspan id="c" y="100"
        style="line-height:40px">c</tspan>&#10;<tspan id="d">d</tspan></text>)svg");
    EXPECT_THAT(startY(document, "#c"), testing::DoubleNear(100.0, 1e-4));
    EXPECT_THAT(startY(document, "#d") - startY(document, "#c"), testing::DoubleNear(40.0, 1e-4));
  }
}

TEST(SVGTextElementPublicApiTests, TallContentBeforeTextPathExpandsContinuedFirstLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  {
    const std::vector<double> distances = LineDistances(CharacterStarts(
        "#t::first-letter { line-height: 80px; }",
        "<text id='t' y='50' style='font-size:10px;line-height:20px;inline-size:100px'>"
        "a<textPath href='#p'>b</textPath>several words that wrap onto some more lines</text>"));
    ASSERT_THAT(distances, testing::SizeIs(testing::Ge(3u)));
    EXPECT_THAT(distances[1], testing::DoubleNear(80.0, 1e-3));
    EXPECT_THAT(distances[2], testing::DoubleNear(20.0, 1e-3));
  }
  {
    const std::vector<double> distances = LineDistances(CharacterStarts(
        "",
        "<text id='t' y='50' style='font-size:10px;line-height:20px;inline-size:100px'>"
        "<tspan style='line-height:80px'>a</tspan><textPath href='#p'>b</textPath>"
        "several words that wrap onto some more lines</text>"));
    ASSERT_THAT(distances, testing::SizeIs(testing::Ge(3u)));
    EXPECT_THAT(distances[1], testing::DoubleNear(80.0, 1e-3));
    EXPECT_THAT(distances[2], testing::DoubleNear(20.0, 1e-3));
  }
}

TEST(SVGTextElementPublicApiTests, TspanLineHeightAppliesToVerticalAndRtlWrappedLines) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto startPos = [](SVGDocument& document, std::string_view selector) {
    return ValueOrTestFailure(
        document.querySelector(selector)->cast<SVGTSpanElement>().getStartPositionOfChar(0));
  };
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="100" y="10" font-size="20" inline-size="40"
        style="writing-mode:vertical-rl;line-height:20px"><tspan id="a">aaa</tspan> <tspan id="b"
        style="line-height:50px">bbb</tspan> <tspan id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startPos(document, "#a").x - startPos(document, "#b").x,
                testing::DoubleNear(20.0, 1e-4));
    EXPECT_THAT(startPos(document, "#b").x - startPos(document, "#c").x,
                testing::DoubleNear(50.0, 1e-4));
  }
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="20" y="10" font-size="20" inline-size="40"
        style="writing-mode:vertical-lr;line-height:20px"><tspan id="a">aaa</tspan> <tspan id="b"
        style="line-height:50px">bbb</tspan> <tspan id="c">ccc</tspan></text>)svg");
    EXPECT_THAT(startPos(document, "#b").x - startPos(document, "#a").x,
                testing::DoubleNear(20.0, 1e-4));
    EXPECT_THAT(startPos(document, "#c").x - startPos(document, "#b").x,
                testing::DoubleNear(50.0, 1e-4));
  }
  {
    SVGDocument document = instantiateSubtree(
        R"svg(<text x="200" y="20" font-size="20" inline-size="40"
        style="direction:rtl;line-height:20px"><tspan id="a">&#x05d0;&#x05d1;&#x05d2;</tspan>
        <tspan id="b" style="line-height:50px">&#x05d3;&#x05d4;&#x05d5;</tspan> <tspan
        id="c">&#x05d6;&#x05d7;&#x05d8;</tspan></text>)svg");
    EXPECT_THAT(startPos(document, "#b").y - startPos(document, "#a").y,
                testing::DoubleNear(20.0, 1e-4));
    EXPECT_THAT(startPos(document, "#c").y - startPos(document, "#b").y,
                testing::DoubleNear(50.0, 1e-4));
  }
}

}  // namespace donner::svg
