#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/Box.h"
#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/FormatNumber.h"
#include "donner/base/Vector2.h"
#include "donner/base/tests/OptionalTestUtils.h"
#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/SVGTextContentElement.h"

using testing::Eq;

namespace donner::script {
namespace {

/// The variables `text`, `span`, `empty`, `link` and `outside` are elements.
class DomTextTest : public DomBindingsTest, public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load(R"(<text id="text" x="10" y="20">AB<tspan id="span" rotate="30">CD</tspan></text>)"
         R"(<text id="empty"/><text><a id="link">E</a></text><tspan id="outside">F</tspan>)");
    ASSERT_THAT(run("const [text, span, empty, link, outside] ="
                    "    ['text', 'span', 'empty', 'link', 'outside'].map("
                    "        (id) => document.getElementById(id));"
                    "const nameOfError = (f) => { try { f(); return 'none'; }"
                    "    catch (e) { return e.name; } };"
                    "const ofCharacter = ['getStartPositionOfChar', 'getEndPositionOfChar',"
                    "    'getExtentOfChar', 'getRotationOfChar'];"),
                Eq(std::nullopt));
  }

  /// Write numbers as `JSON.stringify` writes an array of them.
  std::string json(std::initializer_list<double> numbers) {
    std::string list;
    for (const double number : numbers) {
      list += donner::detail::FormatNumberForSVG(number) + ",";
    }
    return evaluate("JSON.stringify([" + list + "])");
  }
};

TEST_P(DomTextTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

TEST_F(DomTextTest, HasTheValuesOfTheDocument) {
  const auto text = document->querySelector("#text")->cast<svg::SVGTextContentElement>();
  EXPECT_THAT(
      evaluate("JSON.stringify([text.getComputedTextLength(),"
               "    text.getSubStringLength(1, 2)])"),
      Eq(json({text.getComputedTextLength(), ValueOrTestFailure(text.getSubStringLength(1, 2))})));
  for (std::size_t i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    const Vector2d start = ValueOrTestFailure(text.getStartPositionOfChar(i));
    const Vector2d end = ValueOrTestFailure(text.getEndPositionOfChar(i));
    const Box2d extent = ValueOrTestFailure(text.getExtentOfChar(i));
    const double rotation = ValueOrTestFailure(text.getRotationOfChar(i));
    EXPECT_THAT(evaluate("(() => { const [start, end, extent, rotation] = ofCharacter.map("
                         "    (name) => text[name](" +
                         std::to_string(i) +
                         ")); return JSON.stringify([start.x, start.y, end.x, end.y, extent.x,"
                         " extent.y, extent.width, extent.height, rotation]); })()"),
                Eq(json({start.x, start.y, end.x, end.y, extent.topLeft.x, extent.topLeft.y,
                         extent.width(), extent.height(), rotation})));
  }
}

INSTANTIATE_TEST_SUITE_P(
    Text, DomTextTest,
    testing::Values(
        ExpressionCase{"Counts", "[text, span, empty, outside].map((e) => e.getNumberOfChars())",
                       "4,2,0,0"},
        ExpressionCase{"LengthsWithoutCharacters",
                       "[empty, outside].map((e) => e.getComputedTextLength())", "0,0"},
        ExpressionCase{"StartOfTheText",
                       "(() => { const { x, y } = text.getStartPositionOfChar(0);"
                       " return [x, y]; })()",
                       "10,20"},
        ExpressionCase{"SpanCountsItsOwnCharacters",
                       "span.getStartPositionOfChar(0).x === text.getStartPositionOfChar(2).x",
                       "true"},
        ExpressionCase{"Rotation", "[text, span].map((e) => e.getRotationOfChar(0))", "0,30"},
        ExpressionCase{"Classes",
                       "[text.getStartPositionOfChar(0) instanceof DOMPoint,"
                       " text.getEndPositionOfChar(0) instanceof DOMPoint,"
                       " text.getExtentOfChar(0) instanceof DOMRect]",
                       "true,true,true"},
        ExpressionCase{"SubStringEndsWithTheText",
                       "text.getSubStringLength(1, 4294967295) === text.getSubStringLength(1, 3)",
                       "true"},
        ExpressionCase{"CharacterAtAPoint",
                       "(() => { const { x, y, width, height } = text.getExtentOfChar(1);"
                       " return [text.getCharNumAtPosition({x: x + width / 2, y: y + height / 2}),"
                       "     text.getCharNumAtPosition(new DOMPoint(-50, 20)),"
                       "     text.getCharNumAtPosition(), outside.getCharNumAtPosition()]; })()",
                       "1,-1,-1,-1"},
        ExpressionCase{"PointIsNotAnObject", "nameOfError(() => text.getCharNumAtPosition(5))",
                       "TypeError"},
        ExpressionCase{"IndexPastTheEnd",
                       "[...ofCharacter, 'getSubStringLength'].map((name) =>"
                       "    [4, -1, 4294967295].every((index) =>"
                       "        nameOfError(() => text[name](index, 1)) === 'IndexSizeError'))",
                       "true,true,true,true,true"},
        ExpressionCase{"IndexWithoutCharacters",
                       "[empty, outside].map((e) => [...ofCharacter, 'getSubStringLength'].every("
                       "    (name) => nameOfError(() => e[name](0, 0)) === 'IndexSizeError'))",
                       "true,true"},
        ExpressionCase{"IndexIsAnUnsignedLong",
                       "['1', 1.9, 4294967297].every((index) =>"
                       "    text.getStartPositionOfChar(index).x ==="
                       "        text.getStartPositionOfChar(1).x)",
                       "true"},
        ExpressionCase{"TooFewArguments",
                       "[...ofCharacter.map((name) => nameOfError(() => text[name]())),"
                       " nameOfError(() => text.getSubStringLength(0))]",
                       "TypeError,TypeError,TypeError,TypeError,TypeError"},
        ExpressionCase{"ArgumentChangesTheText",
                       "nameOfError(() => text.getStartPositionOfChar("
                       "    { valueOf() { text.textContent = ''; return 0; } }))",
                       "IndexSizeError"},
        // In C++, `<a>` is a text content element too, but its class for scripts is not.
        ExpressionCase{"WrongThis",
                       "[link, document.documentElement, {}].map((self) =>"
                       "    nameOfError(() => text.getNumberOfChars.call(self)))",
                       "TypeError,TypeError,TypeError"}),
    CaseName);

}  // namespace
}  // namespace donner::script
