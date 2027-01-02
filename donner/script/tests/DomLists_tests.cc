#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/SVGElement.h"

using testing::Eq;

namespace donner::script {
namespace {

/// A script and the name of its test.
struct ScriptCase {
  std::string_view name;
  std::string_view code;
};

/// Print the name for a failure of the test.
void PrintTo(const ScriptCase& script, std::ostream* os) {
  *os << script.name;
}

/// The variables `text` and `span` are elements. `a`, `b` and `c` are the items of `text.x`.
class DomListTest : public DomBindingsTest, public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load(R"(<text id="text" x="10 20 30" y="1,2px" rotate="0 90 -45" font-size="20">AB)"
         R"(<tspan id="span">C</tspan></text>)");
    ASSERT_THAT(run("const [text, span] = ['text', 'span'].map("
                    "    (id) => document.getElementById(id));"
                    "const [a, b, c] = [0, 1, 2].map((i) => text.x.baseVal[i]);"
                    "const setX = (value) => text.setAttribute('x', value);"
                    "const valuesOf = (list) => Array.from(list, (item) => item.value).join(' ');"
                    "const nameOfError = (f) => { try { f(); return 'none'; }"
                    "    catch (e) { return e.name; } };"),
                Eq(std::nullopt));
  }
};

TEST_P(DomListTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Read, DomListTest,
    testing::Values(
        ExpressionCase{"Values",
                       "[text.x, text.y, text.dx, text.rotate, span.x]"
                       "    .map((list) => valuesOf(list.baseVal) + '|' + valuesOf(list.animVal))",
                       "10 20 30|10 20 30,1 2|1 2,|,0 90 -45|0 90 -45,|"},
        ExpressionCase{"Length",
                       "[text.x, text.dy, text.rotate]"
                       "    .map(({ baseVal }) => [baseVal.length, baseVal.numberOfItems])",
                       "3,3,0,0,3,3"},
        ExpressionCase{"Classes",
                       "[text.x instanceof SVGAnimatedLengthList,"
                       " text.x.baseVal instanceof SVGLengthList, a instanceof SVGLength,"
                       " text.rotate instanceof SVGAnimatedNumberList,"
                       " text.rotate.baseVal instanceof SVGNumberList,"
                       " text.rotate.baseVal[0] instanceof SVGNumber]",
                       "true,true,true,true,true,true"},
        ExpressionCase{"SameObjects",
                       "[text.x === text.x, text.x.baseVal === text.x.baseVal,"
                       " text.x.baseVal.getItem(1) === b, text.x.animVal[1] === b,"
                       " text.x.animVal[1] === text.x.animVal[1]]",
                       "true,true,true,false,true"},
        ExpressionCase{"Indexes",
                       "[0 in text.x.baseVal, 3 in text.x.baseVal, text.x.baseVal[3],"
                       " Object.keys(text.x.baseVal)]",
                       "true,false,,0,1,2"},
        ExpressionCase{"IndexCannotBeWritten", "(text.x.baseVal[0] = b, text.x.baseVal[0] === a)",
                       "true"},
        ExpressionCase{"GetItemPastTheEnd",
                       "[() => text.x.baseVal.getItem(3), () => text.x.baseVal.getItem(-1),"
                       " () => text.dx.baseVal.getItem(0), () => text.x.baseVal.getItem()]"
                       "    .map(nameOfError)",
                       "IndexSizeError,IndexSizeError,IndexSizeError,TypeError"},
        ExpressionCase{"ArgumentChangesTheList",
                       "nameOfError(() => text.x.baseVal.getItem("
                       "    { valueOf() { setX('1'); return 2; } }))",
                       "IndexSizeError"},
        ExpressionCase{"LongList",
                       "(setX(Array(1000).fill('1').join(' ')), valuesOf(text.x.baseVal).length)",
                       "1999"},
        ExpressionCase{"InvalidAttribute", "(setX('1 2 red'), text.x.baseVal.length)", "0"},
        ExpressionCase{"PercentageOfTheWidthOrTheHeight",
                       "(document.documentElement.setAttribute('viewBox', '0 0 200 100'),"
                       " ['x', 'y', 'dx', 'dy'].map((name) => (text.setAttribute(name, '50%'),"
                       "    text[name].baseVal[0].value)))",
                       "100,50,100,50"},
        ExpressionCase{
            "WrongThis",
            "(() => { const getter = (object, name) => Object.getOwnPropertyDescriptor("
            "    Object.getPrototypeOf(object), name).get;"
            " return [[text.x.baseVal, 'length', text.rotate.baseVal],"
            "     [a, 'value', text.rotate.baseVal[0]], [text.rotate.baseVal[0], 'value', a],"
            "     [text.x, 'baseVal', text.rotate]].map(([object, name, self]) =>"
            "         nameOfError(() => getter(object, name).call(self))); })()",
            "TypeError,TypeError,TypeError,TypeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Write, DomListTest,
    testing::Values(
        ExpressionCase{"Length", "(b.value = 5, [text.getAttribute('x'), b.value])", "10 5 30,5"},
        ExpressionCase{"LengthInOtherWays",
                       "(a.valueAsString = '2em', b.convertToSpecifiedUnits(3),"
                       " c.newValueSpecifiedUnits(5, 7), c.valueInSpecifiedUnits = 8,"
                       " text.getAttribute('x'))",
                       "2em 1em 8px"},
        ExpressionCase{"Number",
                       "(text.rotate.baseVal[1].value = 1.5, text.getAttribute('rotate'))",
                       "0 1.5 -45"},
        ExpressionCase{"KeepsTheObjects",
                       "(a.value = 5, [a, b, c].map((item, i) => text.x.baseVal[i] === item))",
                       "true,true,true"},
        ExpressionCase{"ChangesAnimVal",
                       "(() => { const item = text.x.animVal[0]; a.value = 5; return item.value;"
                       " })()",
                       "5"},
        ExpressionCase{"AnimValIsReadOnly",
                       "[() => { text.x.animVal[0].value = 1; },"
                       " () => { text.rotate.animVal[0].value = 1; },"
                       " () => text.x.animVal[0].convertToSpecifiedUnits(5)].map(nameOfError)",
                       "NoModificationAllowedError,NoModificationAllowedError,"
                       "NoModificationAllowedError"}),
    CaseName);

// The steps that SVG 2 calls "synchronize a list interface object".
INSTANTIATE_TEST_SUITE_P(
    Synchronize, DomListTest,
    testing::Values(
        ExpressionCase{"SameLength",
                       "(setX('4 5 6'), [a, b, c].map((item, i) =>"
                       "    [item.value, text.x.baseVal[i] === item]))",
                       "4,true,5,true,6,true"},
        ExpressionCase{
            "Longer",
            "(setX('4 5 6 7'), [a.value, text.x.baseVal[0] === a, text.x.baseVal[3].value])",
            "4,true,7"},
        ExpressionCase{"WriteAfterLonger", "(setX('4 5 6 7'), a.value = 1, text.getAttribute('x'))",
                       "1 5 6 7"},
        ExpressionCase{"ShorterDetachesOnlyTheItemsPastTheEnd",
                       "(setX('4 5'), [a.value, text.x.baseVal[0] === a, c.value,"
                       "    text.x.baseVal.length])",
                       "4,true,30,2"},
        ExpressionCase{"DetachedItemStaysDetached",
                       "(setX('4'), setX('5 6 7'), [a.value, c.value, text.x.baseVal[2] === c])",
                       "5,30,false"},
        ExpressionCase{"DetachedItemDoesNotChangeTheDocument",
                       "(setX('4'), c.value = 1, [text.getAttribute('x'), c.value])", "4,1"},
        ExpressionCase{"DetachedItemOfAnimValCanBeWritten",
                       "(() => { const item = text.rotate.animVal[2];"
                       " text.setAttribute('rotate', '4'); item.value = 1;"
                       " return [text.getAttribute('rotate'), item.value]; })()",
                       "4,1"},
        ExpressionCase{"DetachedItemHasNoViewportAndNoFont",
                       "(setX('1 50% 2em'), setX('1'), [b.value, c.value,"
                       "    (c.convertToSpecifiedUnits(2), c.valueAsString)])",
                       "50,32,32%"},
        ExpressionCase{"InvalidAttributeDetachesAll",
                       "(setX('red'), setX('4 5 6'), [a.value, text.x.baseVal[0] === a])",
                       "10,false"},
        ExpressionCase{"RemovedAttribute",
                       "[() => text.removeAttribute('x'), () => text.toggleAttribute('x'),"
                       " () => text.removeAttributeNS(null, 'x')].map((remove) => {"
                       "    setX('7'); const item = text.x.baseVal[0]; remove(); setX('8');"
                       "    return [item.value, text.x.baseVal[0].value]; })",
                       "7,8,7,8,7,8"},
        ExpressionCase{"ValueDetachesTheItem",
                       "(c.value = { valueOf() { setX('4'); return 1; } },"
                       "    [text.getAttribute('x'), c.value])",
                       "4,1"},
        ExpressionCase{"UnitDetachesTheItem",
                       "(setX('50%'), ((item) => {"
                       "    item.convertToSpecifiedUnits({ valueOf() {"
                       "        text.removeAttribute('x'); return item.SVG_LENGTHTYPE_PX; } });"
                       "    return [text.hasAttribute('x'), item.valueAsString]; })("
                       "    text.x.baseVal[0]))",
                       "false,50px"}),
    CaseName);

TEST_F(DomListTest, ItemsShowAChangeByTheProgram) {
  svg::SVGElement text = document->getElementById("text").value();
  ASSERT_THAT(text.setAttribute("x", "4 5"), Succeeds());
  EXPECT_THAT(evaluate("[a.value, b.value, c.value, text.x.baseVal.length]"), Eq("4,5,30,2"));
}

TEST_F(DomListTest, ItemKeepsItsElement) {
  ASSERT_THAT(run("var item = (() => { const element = span.cloneNode();"
                  "    element.setAttribute('x', '1 2'); return element.x.baseVal[1]; })();"),
              Eq(std::nullopt));
  const std::size_t withoutItem = document->elementCount() - 1;
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(withoutItem + 1));
  EXPECT_THAT(evaluate("item.value"), Eq("2"));

  EXPECT_THAT(run("item = null"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(withoutItem));
}

TEST_F(DomListTest, DetachedItemDoesNotKeepItsElement) {
  ASSERT_THAT(run("var item = (() => { const element = span.cloneNode();"
                  "    element.setAttribute('x', '1 2'); const item = element.x.baseVal[1];"
                  "    element.removeAttribute('x'); return item; })();"),
              Eq(std::nullopt));
  const std::size_t withoutElement = document->elementCount() - 1;
  bindings->collectRemovedElements();
  EXPECT_THAT(document->elementCount(), Eq(withoutElement));
  EXPECT_THAT(evaluate("item.value"), Eq("2"));
}

/// Math functions of the items have to fit into the memory limit. `value` takes about 8 KB, because
/// it has 257 operations and space for 512. The script keeps 60 of them, so the limit has space for
/// three more.
class DomListMemoryTest : public DomBindingsTest, public testing::WithParamInterface<ScriptCase> {
protected:
  void SetUp() override {
    ScriptOptions options = TestOptions();
    options.limits.memoryBytes = 512 * 1024;
    load(R"(<text id="text">A</text>)", std::move(options));
    ASSERT_THAT(run("const text = document.getElementById('text');"
                    "const setX = (value) => text.setAttribute('x', value);"
                    "const readItems = () => Array.from(text.x.baseVal);"
                    "const value = 'calc(1%' + '*2'.repeat(128) + ')';"
                    "setX('0 '.repeat(60)); const kept = readItems(); setX('');"
                    "for (const item of kept) item.valueAsString = value;"),
                Eq(std::nullopt));
  }
};

class DomListTooMuchMemoryTest : public DomListMemoryTest {};

TEST_P(DomListTooMuchMemoryTest, EndsTheScript) {
  EXPECT_THAT(run(GetParam().code), IsError(ScriptErrorType::MemoryLimit));
}

INSTANTIATE_TEST_SUITE_P(
    Limit, DomListTooMuchMemoryTest,
    testing::Values(ScriptCase{"NewItems", "setX((value + ' ').repeat(5)); readItems();"},
                    ScriptCase{"ItemsWithNewValues",
                               "setX('0 '.repeat(5)); const items = readItems();"
                               "setX((value + ' ').repeat(5)); text.x.baseVal.length;"},
                    ScriptCase{"DetachedItems",
                               "setX('0 '.repeat(5)); const items = readItems(); setX('');"
                               "for (const item of items) item.valueAsString = value;"}),
    [](const auto& info) { return std::string(info.param.name); });

/// The values of a list take memory as soon as the script uses the list, also without an item. The
/// limit has space for 64 values like those of \ref DomListMemoryTest, and the list has 70.
TEST_F(DomBindingsTest, ListTakesTooMuchMemoryWithoutItems) {
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 512 * 1024;
  load(R"(<text id="text">A</text>)", std::move(options));
  EXPECT_THAT(run("const text = document.getElementById('text');"
                  "text.setAttribute('x', ('calc(1%' + '*2'.repeat(128) + ') ').repeat(70));"
                  "text.x.baseVal.length;"),
              IsError(ScriptErrorType::MemoryLimit));
}

class DomListFreedMemoryTest : public DomListMemoryTest {};

TEST_P(DomListFreedMemoryTest, DoesNotCount) {
  EXPECT_THAT(run(GetParam().code), Eq(std::nullopt));
}

INSTANTIATE_TEST_SUITE_P(
    Limit, DomListFreedMemoryTest,
    testing::Values(ScriptCase{"ReplacedValues",
                               "for (let i = 0; i < 5; ++i) kept[0].valueAsString = value;"},
                    ScriptCase{"FreedItems",
                               "for (let i = 0; i < 5; ++i) {"
                               "  setX('0'); const [item] = readItems(); setX('');"
                               "  item.valueAsString = value; }"}),
    [](const auto& info) { return std::string(info.param.name); });

}  // namespace
}  // namespace donner::script
