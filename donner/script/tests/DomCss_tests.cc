#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>

#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::Eq;

namespace donner::script {
namespace {

/// Expressions with the object `CSS`.
class CssExpressionTest : public DomBindingsTest,
                          public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load("");
    ASSERT_THAT(run("const nameOfError = (f) => { try { f(); return 'none'; }"
                    "    catch (e) { return e.name; } };"
                    // The arguments of the calls that do not return `expected`.
                    "const others = (expected, ...calls) => calls"
                    "    .filter((call) => CSS.supports(...[call].flat()) !== expected)"
                    "    .map((call) => JSON.stringify(call));"),
                Eq(std::nullopt));
  }
};

TEST_P(CssExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Object, CssExpressionTest,
    testing::Values(
        ExpressionCase{"IsANamespace",
                       "(() => { const {writable, enumerable, configurable} ="
                       "      Object.getOwnPropertyDescriptor(globalThis, 'CSS');"
                       "  return [writable, enumerable, configurable, typeof CSS,"
                       "      Object.getPrototypeOf(CSS) === Object.prototype]; })()",
                       "true,false,true,object,true"},
        ExpressionCase{"Supports", "[Object.keys(CSS), CSS.supports.length]", "supports,1"},
        ExpressionCase{"NeedsAnArgument", "nameOfError(() => CSS.supports())", "TypeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Property, CssExpressionTest,
    testing::Values(
        ExpressionCase{"Supported",
                       "others(true, ['fill', 'red'], ['cx', '10px'], ['marker', 'none'],"
                       "    ['d', 'path(\"M0 0H9\")'], ['fill', ' red '], ['fill', 'inherit'],"
                       "    ['fill', 'var(--a)'], ['stroke-width', '2'])",
                       ""},
        ExpressionCase{"NotSupported",
                       "others(false, ['unknown', 'red'], ['fill', 'unknown'], ['cx', '10'],"
                       "    ['r', '-1px'], ['d', 'path(\"X\")'], ['fill', 'var(1)'],"
                       "    ['fill', 'red blue'])",
                       ""},
        ExpressionCase{"UpperCase",
                       "others(true, ['FILL', 'red'], ['Stroke-Width', '2PX'], ['fill', 'RED'])",
                       ""},
        // The name is not parsed, so it has no spaces, comments or escapes.
        ExpressionCase{"NameIsOnlyAName",
                       "others(false, ['', 'red'], [' fill', 'red'], ['fill ', 'red'],"
                       "    ['fill/**/', 'red'], ['\\\\66 ill', 'red'], ['fill:', 'red'],"
                       "    ['strokeWidth', '2'], ['stroke: red; fill', 'red'])",
                       ""},
        ExpressionCase{"CustomProperty",
                       "others(true, ['--a', 'x'], ['--A', '1 2'], ['--a b', 'x'], ['--a', ''],"
                       "    ['--a', ' '], ['--a', '{a;b!}'], ['--a', 'var(--b, )'])",
                       ""},
        ExpressionCase{"CustomPropertyThatIsNotValid",
                       "others(false, ['--', 'x'], ['-a', 'x'], ['--a', 'x;'], ['--a', 'x;y'],"
                       "    ['--a', 'x ! y'], ['--a', '}'], ['--a', 'var(1)'])",
                       ""},
        ExpressionCase{"EmptyValue",
                       "others(false, ['fill', ''], ['fill', ' '], ['stroke-dasharray', ''], "
                       "'(stroke-dasharray:)')",
                       ""},
        // `!important` belongs to a declaration, and not to its value.
        ExpressionCase{"Important",
                       "others(false, ['fill', 'red !important'], ['fill', 'red!IMPORTANT'],"
                       "    ['fill', '!important'], ['--a', 'x !important'])",
                       ""},
        ExpressionCase{"ValueEndsTheDeclaration",
                       "others(false, ['fill', 'red;'], ['fill', 'red; stroke: red'],"
                       "    ['fill', 'red)'], ['fill', 'red}'])",
                       ""},
        // The end of the text closes what is open, as in a style sheet.
        ExpressionCase{"UnfinishedValue",
                       "others(true, ['fill', 'rgb(1, 2, 3'], ['fill', 'var(--a'],"
                       "    ['fill', 'red /*'])",
                       ""},
        ExpressionCase{"ArgumentsBecomeText",
                       "[CSS.supports({toString: () => 'fill'}, ['red']),"
                       " CSS.supports('--a', undefined), CSS.supports('fill', null)]",
                       "true,true,false"},
        ExpressionCase{"UndefinedIsAValue", "CSS.supports('(fill: red)', undefined)", "false"},
        ExpressionCase{"ConvertsBothArgumentsFirst",
                       "(() => { const log = [];"
                       "  const text = (value) => ({ toString() { log.push(value);"
                       "      return value; } });"
                       "  return [CSS.supports(text('unknown'), text('red')), ...log]; })()",
                       "false,unknown,red"},
        ExpressionCase{"ArgumentThatThrows",
                       "(() => { const bad = { toString() { throw new RangeError(); } };"
                       "  return [nameOfError(() => CSS.supports(bad)),"
                       "      nameOfError(() => CSS.supports('unknown', bad))]; })()",
                       "RangeError,RangeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Condition, CssExpressionTest,
    testing::Values(
        ExpressionCase{"Parentheses",
                       "others(true, '(fill: red)', ' ( FILL : red ) ', '((fill: red))',"
                       "    '(fill: red !important)', '(--a: x)', '(--a:)')",
                       ""},
        ExpressionCase{
            "NoParentheses",
            "others(true, 'fill: red', ' fill:red ', 'FILL: red', 'fill: red !important',"
            "    '--a: x', '--a:', 'fill: unknown var(--a)')",
            ""},
        ExpressionCase{"Operators",
                       "others(true, '(fill: red) and (stroke: blue)', 'not (fill: unknown)',"
                       "    '(unknown: red) or (fill: red)', 'NOT (unknown)',"
                       "    '((fill: red) or (a: b)) and (not (a: b))')",
                       ""},
        ExpressionCase{"False",
                       "others(false, '(fill: unknown)', 'unknown: red', 'not (fill: red)',"
                       "    '(fill: red) and (a: b)', '(fill:)', 'fill:', '(--a: var(1))',"
                       "    '(--a: x ! y)')",
                       ""},
        ExpressionCase{"NotACondition",
                       "others(false, '', ' ', '()', 'fill', '(fill: red) and', 'not',"
                       "    '(fill: red) (fill: red)', 'fill: red;', '(fill: red;)',"
                       "    '(fill: red) and (fill: red) or (fill: red)')",
                       ""},
        ExpressionCase{"Selector",
                       "others(true, 'selector(rect > g)', 'selector(:is(rect, [a=b]))',"
                       "    'selector(*|a)', 'selector(|a)', 'selector([*|a])',"
                       "    'not selector(:is(rect, !))')",
                       ""},
        ExpressionCase{"SelectorThatIsNotSupported",
                       "others(false, 'selector()', 'selector(!)', 'selector(rect, g)',"
                       "    'selector(:is(rect, !))')",
                       ""},
        // There is no `@namespace` rule for a condition of a script.
        ExpressionCase{"SelectorWithANamespacePrefix",
                       "others(false, 'selector(a|b)', 'selector(g > a|*)', 'selector([a|b])',"
                       "    'selector(:not(a|b))', 'selector(:nth-child(1 of a|b))')",
                       ""},
        ExpressionCase{"OtherFunctions",
                       "others(false, 'font-tech(color-COLRv1)', 'font-format(opentype)',"
                       "    'unknown(1)') + others(true, 'not font-tech(color-COLRv1)')",
                       ""},
        ExpressionCase{"Unfinished",
                       "others(true, '(fill: red', 'fill: rgb(1, 2, 3', '(fill: rgb(1, 2, 3',"
                       "    'selector(rect', '(fill: red /*', 'fill: red /*')",
                       ""},
        ExpressionCase{"ConvertsTheArgumentOnce",
                       "(() => { let count = 0;"
                       "  const text = { toString() { ++count; return 'fill: red'; } };"
                       "  return [CSS.supports(text), count]; })()",
                       "true,1"}),
    CaseName);

// The same limits as for a rule of a style sheet. A condition that is over one of them is false as
// a whole, also if its first part is true or if it starts with `not`.
INSTANTIATE_TEST_SUITE_P(
    Limits, CssExpressionTest,
    testing::Values(
        ExpressionCase{"Nesting",
                       "[64, 65, 100000].map((depth) => CSS.supports("
                       "    '('.repeat(depth) + 'fill: red' + ')'.repeat(depth)))",
                       "true,false,false"},
        ExpressionCase{"NestingWithNot",
                       "[64, 65, 100000].map((depth) => CSS.supports("
                       "    'not ' + '('.repeat(depth) + 'a: b' + ')'.repeat(depth)))",
                       "true,false,false"},
        ExpressionCase{"Length",
                       "[1000, 5000, 100000].map((count) =>"
                       "    CSS.supports('(fill:red)' + ' or (fill:red)'.repeat(count)))",
                       "true,false,false"},
        ExpressionCase{"NestingInAValue",
                       "[64, 65, 100000].map((depth) => CSS.supports("
                       "    '--a', '('.repeat(depth) + 'x' + ')'.repeat(depth)))",
                       "true,false,false"},
        ExpressionCase{"LengthOfAValue",
                       "[5000, 20000].map((count) => CSS.supports('--a', 'x '.repeat(count)))",
                       "true,false"}),
    CaseName);

}  // namespace
}  // namespace donner::script
