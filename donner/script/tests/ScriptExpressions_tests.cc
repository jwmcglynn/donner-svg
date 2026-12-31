/// @file
/// How the engine groups operators. A patch changes the engine's parser for binary operators, so
/// these tests have to pass with and without it, and with each new release of the engine.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/script/QuickJsSymbols.h"
#include "donner/script/ScriptEngine.h"
#include "quickjs.h"

#ifndef __has_feature
#define __has_feature(feature) 0
#endif

namespace donner::script {
namespace {

using testing::AllOf;
using testing::Eq;
using testing::Field;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Ne;
using testing::NotNull;
using testing::Optional;
using testing::StartsWith;

/// A binary operator. An operator with a lower level binds its operands first.
struct BinaryOperator {
  std::string_view text;
  int level;
};

/// All binary operators, except those that do not always evaluate the right side.
constexpr std::array kOperators = {
    BinaryOperator{"**", 0},  BinaryOperator{"*", 1},  BinaryOperator{"/", 1},
    BinaryOperator{"%", 1},   BinaryOperator{"+", 2},  BinaryOperator{"-", 2},
    BinaryOperator{"<<", 3},  BinaryOperator{">>", 3}, BinaryOperator{">>>", 3},
    BinaryOperator{"<", 4},   BinaryOperator{">", 4},  BinaryOperator{"<=", 4},
    BinaryOperator{">=", 4},  BinaryOperator{"in", 4}, BinaryOperator{"instanceof", 4},
    BinaryOperator{"==", 5},  BinaryOperator{"!=", 5}, BinaryOperator{"===", 5},
    BinaryOperator{"!==", 5}, BinaryOperator{"&", 6},  BinaryOperator{"^", 7},
    BinaryOperator{"|", 8},
};

/// Whether `a first b second c` is `(a first b) second c`. Only `**` starts with the right side.
bool FirstBindsFirst(const BinaryOperator& first, const BinaryOperator& second) {
  return first.level < second.level || (first.level == second.level && first.level != 0);
}

/// Calls \p check with each pair of operators.
template <typename Check>
void ForEachPair(Check check) {
  for (const BinaryOperator& first : kOperators) {
    for (const BinaryOperator& second : kOperators) {
      check(first, second);
    }
  }
}

/// Replaces each `@` in \p pattern.
std::string WithOperator(std::string_view pattern, std::string_view text) {
  std::string result;
  for (const char c : pattern) {
    if (c == '@') {
      result += text;
    } else {
      result += c;
    }
  }
  return result;
}

/// Defines `operand(name, value)`, which adds the name to `log` and returns the value.
constexpr std::string_view kLoggedOperand =
    "var log = ''; const operand = (name, value) => { log += name; return value; };";

class ScriptExpressionTest : public testing::Test {
protected:
  void SetUp() override { ASSERT_THAT(engine, NotNull()); }

  /// Get the value of an expression as text.
  std::string evaluate(std::string_view expression) {
    const std::optional<ScriptError> error =
        engine->run({.code = "throw String((" + std::string(expression) + "));"});
    return error ? error->message : "no value";
  }

  /// Evaluate an expression with the function of \ref kLoggedOperand. Get the names of the operands
  /// that it evaluated, and its value.
  std::string valueAndLog(const std::string& expression) {
    return evaluate("(log = '', ((value) => log + ' ' + value)(" + expression + "))");
  }

  /// Compile \p code without running it. The result has no positions in the source.
  std::vector<std::uint8_t> bytecode(const std::string& code) {
    std::vector<std::uint8_t> result;
    const std::optional<ScriptError> error = engine->call([&](JSContext* context) {
      const JSValue function = JS_Eval(context, code.c_str(), code.size(), "script",
                                       JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
      if (JS_IsException(function)) {
        return false;
      }
      std::size_t size = 0;
      std::uint8_t* bytes = JS_WriteObject(context, &size, function,
                                           JS_WRITE_OBJ_BYTECODE | JS_WRITE_OBJ_STRIP_DEBUG);
      JS_FreeValue(context, function);
      if (bytes == nullptr) {
        return false;
      }
      result.assign(bytes, bytes + size);
      js_free(context, bytes);
      return true;
    });
    EXPECT_THAT(error, Eq(std::nullopt)) << code;
    return result;
  }

  std::unique_ptr<ScriptEngine> engine =
      ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1)}});
};

/// @test Each pair of operators gives the same instructions as with parentheses around the operator
/// that binds first, and other instructions than with parentheses around the other one.
TEST_F(ScriptExpressionTest, EachPairOfOperatorsHasTheRightOrder) {
  ForEachPair([&](const BinaryOperator& first, const BinaryOperator& second) {
    const std::string x(first.text);
    const std::string y(second.text);
    const std::string left = "(a " + x + " b) " + y + " c";
    const std::string right = "a " + x + " (b " + y + " c)";
    const std::string plain = "a " + x + " b " + y + " c";
    const bool leftFirst = FirstBindsFirst(first, second);
    EXPECT_THAT(bytecode(plain), Eq(bytecode(leftFirst ? left : right))) << plain;
    EXPECT_THAT(bytecode(plain), Ne(bytecode(leftFirst ? right : left))) << plain;
  });
}

/// Puts parentheses around each operator of \p operators, which stand between \p operands.
std::string WithParentheses(std::span<const BinaryOperator> operators,
                            std::span<const std::string_view> operands) {
  if (operators.empty()) {
    return std::string(operands.front());
  }
  // The operator that runs last has both sides as its operands.
  std::size_t last = 0;
  for (std::size_t i = 1; i < operators.size(); ++i) {
    if (FirstBindsFirst(operators[last], operators[i])) {
      last = i;
    }
  }
  return "(" + WithParentheses(operators.first(last), operands.first(last + 1)) + " " +
         std::string(operators[last].text) + " " +
         WithParentheses(operators.subspan(last + 1), operands.subspan(last + 1)) + ")";
}

/// @test Three operators in a row, so that the level also goes down and up again. One operator for
/// each level is enough, because the test above has all pairs.
TEST_F(ScriptExpressionTest, ThreeOperatorsOfAnyLevelsHaveTheRightOrder) {
  constexpr std::array kLevels = {
      BinaryOperator{"**", 0}, BinaryOperator{"/", 1},  BinaryOperator{"-", 2},
      BinaryOperator{"<<", 3}, BinaryOperator{"in", 4}, BinaryOperator{"!=", 5},
      BinaryOperator{"&", 6},  BinaryOperator{"^", 7},  BinaryOperator{"|", 8},
  };
  constexpr std::array<std::string_view, 4> kOperands = {"a", "b", "c", "d"};
  for (std::size_t i = 0; i < kLevels.size() * kLevels.size() * kLevels.size(); ++i) {
    const std::array operators = {kLevels[i / 81], kLevels[i / 9 % 9], kLevels[i % 9]};
    std::string plain = "a";
    for (std::size_t j = 0; j < operators.size(); ++j) {
      plain += " " + std::string(operators[j].text) + " " + std::string(kOperands[j + 1]);
    }
    const std::string grouped = WithParentheses(operators, kOperands);
    EXPECT_THAT(bytecode(plain), Eq(bytecode(grouped))) << plain << " and " << grouped;
  }
}

/// An expression with `@` for a binary operator, and the same expression with parentheses.
struct Grouping {
  std::string_view expression;
  std::string_view expected;
};

void PrintTo(const Grouping& grouping, std::ostream* os) {
  *os << grouping.expression;
}

class ScriptGroupingTest : public ScriptExpressionTest,
                           public testing::WithParamInterface<Grouping> {};

TEST_P(ScriptGroupingTest, IsTheSameForEachBinaryOperator) {
  for (const BinaryOperator& binary : kOperators) {
    const std::string expression = WithOperator(GetParam().expression, binary.text);
    EXPECT_THAT(bytecode(expression), Eq(bytecode(WithOperator(GetParam().expected, binary.text))))
        << expression;
  }
}

INSTANTIATE_TEST_SUITE_P(
    OperatorsThatBindLater, ScriptGroupingTest,
    testing::Values(Grouping{"a @ b && c", "(a @ b) && c"}, Grouping{"a && b @ c", "a && (b @ c)"},
                    Grouping{"a @ b || c", "(a @ b) || c"}, Grouping{"a || b @ c", "a || (b @ c)"},
                    Grouping{"a @ b ?? c", "(a @ b) ?? c"}, Grouping{"a ?? b @ c", "a ?? (b @ c)"},
                    Grouping{"a @ b ? c : d", "(a @ b) ? c : d"},
                    Grouping{"a ? b @ c : d", "a ? (b @ c) : d"},
                    Grouping{"a ? b : c @ d", "a ? b : (c @ d)"},
                    Grouping{"a = b @ c", "a = (b @ c)"}, Grouping{"a += b @ c", "a += (b @ c)"},
                    Grouping{"a @ b, c", "(a @ b), c"}, Grouping{"a, b @ c", "a, (b @ c)"}));

INSTANTIATE_TEST_SUITE_P(
    OperatorsThatBindEarlier, ScriptGroupingTest,
    testing::Values(
        Grouping{"a @ -b", "a @ (-b)"}, Grouping{"a @ +b", "a @ (+b)"},
        Grouping{"a @ !b", "a @ (!b)"}, Grouping{"a @ ~b", "a @ (~b)"},
        Grouping{"a @ typeof b", "a @ (typeof b)"}, Grouping{"a @ void b", "a @ (void b)"},
        Grouping{"a @ delete b.c", "a @ (delete b.c)"}, Grouping{"a @ ++b", "a @ (++b)"},
        Grouping{"a @ b--", "a @ (b--)"}, Grouping{"++a @ b", "(++a) @ b"},
        Grouping{"a-- @ b", "(a--) @ b"}, Grouping{"a.b @ c(d)[e]", "(a.b) @ (c(d)[e])"},
        Grouping{"new a @ new b(c)", "(new a) @ (new b(c))"}, Grouping{"a @ !-b", "a @ (!(-b))"},
        Grouping{"a @ typeof - -b", "a @ (typeof (-(-b)))"},
        Grouping{"async () => a @ await b", "async () => a @ (await b)"}));

/// @test These operators cannot stand before the left side of `**`.
TEST_F(ScriptExpressionTest, UnaryOperatorsBindBeforeAllOperatorsExceptPower) {
  for (const std::string_view unary : {"-", "+", "!", "~", "typeof ", "void ", "delete "}) {
    const std::string operand = std::string(unary) + "a.b";
    for (const BinaryOperator& binary : kOperators) {
      const std::string expression = WithOperator(operand + " @ c", binary.text);
      if (binary.level == 0) {
        EXPECT_THAT(engine->run({.code = "() => " + expression}),
                    Optional(Field("message", &ScriptError::message, HasSubstr("SyntaxError"))))
            << expression;
      } else {
        EXPECT_THAT(bytecode(expression),
                    Eq(bytecode(WithOperator("(" + operand + ") @ c", binary.text))))
            << expression;
      }
    }
  }
}

/// @test `&&` binds before `||`, in all chains of up to four of these operators. Parentheses stand
/// only around operands of `||` that have a `&&`. So both expressions have the same jumps.
TEST_F(ScriptExpressionTest, AndBindsBeforeOr) {
  constexpr std::array<std::string_view, 5> kOperands = {"a", "b | c", "d", "e == f", "g"};
  for (std::size_t count = 1; count < kOperands.size(); ++count) {
    for (unsigned ands = 0; ands < 1u << count; ++ands) {
      std::string plain;
      std::string grouped;
      for (std::size_t i = 0; i <= count; ++i) {
        const bool andBefore = i > 0 && (ands >> (i - 1) & 1) != 0;
        const bool andAfter = i < count && (ands >> i & 1) != 0;
        const std::string before = i == 0 ? "" : andBefore ? " && " : " || ";
        plain += before + std::string(kOperands[i]);
        grouped += before + (andAfter && !andBefore ? "(" : "") + std::string(kOperands[i]) +
                   (andBefore && !andAfter ? ")" : "");
      }
      EXPECT_THAT(bytecode(plain), Eq(bytecode(grouped))) << plain << " and " << grouped;
    }
  }
}

/// @test Chains of `&&` and `||` evaluate only the operands that they need, in order, and have the
/// value of the last one. The expected result does not come from the engine.
TEST_F(ScriptExpressionTest, AndAndOrStopAtTheRightOperand) {
  constexpr std::size_t kCount = 4;
  constexpr std::array<std::string_view, kCount> kTrue = {"1", "2", "3", "4"};
  constexpr std::array<std::string_view, kCount> kFalse = {"0", "null", "NaN", "undefined"};
  ASSERT_THAT(engine->run({.code = std::string(kLoggedOperand)}), Eq(std::nullopt));
  for (unsigned ands = 0; ands < 1u << (kCount - 1); ++ands) {
    for (unsigned values = 0; values < 1u << kCount; ++values) {
      std::string expression;
      std::string log;
      std::string_view text;
      bool result = false;
      bool ended = false;
      for (std::size_t i = 0; i < kCount; ++i) {
        const bool isAnd = i > 0 && (ands >> (i - 1) & 1) != 0;
        const bool value = (values >> i & 1) != 0;
        const std::string name(1, static_cast<char>('a' + i));
        expression += i == 0 ? "" : isAnd ? " && " : " || ";
        const std::string_view operand = value ? kTrue[i] : kFalse[i];
        expression += "operand('" + name + "', " + std::string(operand) + ")";
        // After a true operand of `||`, nothing is evaluated.
        ended = ended || (i > 0 && !isAnd && result);
        if (!ended && (!isAnd || result)) {
          log += name;
          text = operand;
          result = value;
        }
      }
      EXPECT_THAT(valueAndLog(expression), Eq(log + " " + std::string(text))) << expression;
    }
  }
}

/// @test A chain of `??` ends at the first operand that is neither null nor undefined.
TEST_F(ScriptExpressionTest, NullishCoalescingStopsAtTheRightOperand) {
  constexpr std::array<std::string_view, 4> kValues = {"null", "undefined", "0", "false"};
  ASSERT_THAT(engine->run({.code = std::string(kLoggedOperand)}), Eq(std::nullopt));
  for (std::size_t i = 0; i < 64; ++i) {
    const std::array operands = {kValues[i / 16], kValues[i / 4 % 4], kValues[i % 4]};
    std::string expression;
    std::string log;
    std::string_view text = "null";
    for (std::size_t j = 0; j < operands.size(); ++j) {
      const std::string name(1, static_cast<char>('a' + j));
      expression += std::string(j == 0 ? "" : " ?? ") + "operand('" + name + "', " +
                    std::string(operands[j]) + ")";
      if (text == "null" || text == "undefined") {
        log += name;
        text = operands[j];
      }
    }
    EXPECT_THAT(valueAndLog(expression), Eq(log + " " + std::string(text))) << expression;
  }
}

/// @test Operands are evaluated once and from the left, also if the right operator binds first.
TEST_F(ScriptExpressionTest, OperandsAreEvaluatedOnceFromTheLeft) {
  ASSERT_THAT(engine->run({.code = R"(
    var log = '';
    const operand = (name) => { log += name; return function () {}; };
  )"}),
              Eq(std::nullopt));
  ForEachPair([&](const BinaryOperator& first, const BinaryOperator& second) {
    const std::string expression = "operand('a') " + std::string(first.text) + " operand('b') " +
                                   std::string(second.text) + " operand('c')";
    // The right side of `instanceof` can be a value that is not a function.
    EXPECT_THAT(engine->run({.code = "log = ''; try { " + expression + "; } catch {}"}),
                Eq(std::nullopt));
    EXPECT_THAT(evaluate("log"), Eq("abc")) << expression;
  });
}

/// @test Each operator uses the position of the last operand before it. So the position also says
/// which operator ran first. Equality is not in this test, because it accepts these operands.
TEST_F(ScriptExpressionTest, ErrorsHaveThePositionOfTheOperatorThatFailed) {
  constexpr int kEquality = 5;
  ASSERT_THAT(
      engine->run({.code = "var position; const bad = {[Symbol.toPrimitive]: 'no function'};"}),
      Eq(std::nullopt));
  ForEachPair([&](const BinaryOperator& first, const BinaryOperator& second) {
    if (first.level == kEquality || second.level == kEquality) {
      return;
    }
    const std::string x(first.text);
    const std::string y(second.text);
    const std::string code = "(() => { try { return bad\n " + x + " bad\n  " + y +
                             " bad;\n} catch (error) {"
                             "  position = /script:(\\d+:\\d+)/.exec(error.stack)[1]; } })();";
    EXPECT_THAT(engine->run({.code = code}), Eq(std::nullopt)) << code;
    EXPECT_THAT(evaluate("position"),
                Eq(FirstBindsFirst(first, second) ? "2:" + std::to_string(x.size() + 3)
                                                  : "3:" + std::to_string(y.size() + 4)))
        << code;
  });
}

struct ExpressionCase {
  std::string_view expression;
  std::string_view expected;
};

void PrintTo(const ExpressionCase& param, std::ostream* os) {
  *os << param.expression;
}

class ScriptExpressionValueTest : public ScriptExpressionTest,
                                  public testing::WithParamInterface<ExpressionCase> {};

TEST_P(ScriptExpressionValueTest, HasTheValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    SameLevel, ScriptExpressionValueTest,
    testing::Values(ExpressionCase{"7 - 2 - 1", "4"}, ExpressionCase{"16 / 4 / 2", "2"},
                    ExpressionCase{"17 % 10 % 4", "3"}, ExpressionCase{"7 % 4 * 2", "6"},
                    ExpressionCase{"1 + 2 + '3' + 4", "334"}, ExpressionCase{"1 << 2 << 3", "32"},
                    ExpressionCase{"-1 >>> 28 >> 1", "7"}, ExpressionCase{"1 < 2 < 3", "true"},
                    ExpressionCase{"3 > 2 > 1", "false"}, ExpressionCase{"2 == 2 == 2", "false"},
                    ExpressionCase{"2 != 1 === true", "true"}, ExpressionCase{"2 ** 3 ** 2", "512"},
                    ExpressionCase{"(2 ** 3) ** 2", "64"}));

INSTANTIATE_TEST_SUITE_P(
    Power, ScriptExpressionValueTest,
    testing::Values(ExpressionCase{"2 ** -1", "0.5"}, ExpressionCase{"(-2) ** 2", "4"},
                    ExpressionCase{"-(2 ** 2)", "-4"}, ExpressionCase{"2 * 3 ** 2", "18"},
                    ExpressionCase{"2 ** 3 * 2", "16"}, ExpressionCase{"2 ** 3 ** 1 + 1", "9"}));

INSTANTIATE_TEST_SUITE_P(
    Mixed, ScriptExpressionValueTest,
    testing::Values(ExpressionCase{"1 + 2 * 3 - 4 / 2", "5"},
                    ExpressionCase{"1 | 2 ^ 3 & 4 == 4 < 5 << 1 + 2 * 3 ** 2", "3"},
                    ExpressionCase{"2 ** 3 * 5 + 1 >> 1 < 21 == 1 & 3 ^ 6 | 8", "15"},
                    ExpressionCase{"5 & 3 | 4 ^ 1", "5"},
                    ExpressionCase{"'b' in {b: 1} instanceof Object", "false"},
                    ExpressionCase{"[] instanceof Array == true", "true"},
                    ExpressionCase{"1 + 1 in [5, 6, 7]", "true"}));

INSTANTIATE_TEST_SUITE_P(
    LogicalConditionalAndAssignment, ScriptExpressionValueTest,
    testing::Values(
        ExpressionCase{"!!5 && - -5", "5"}, ExpressionCase{"typeof void 0", "undefined"},
        ExpressionCase{"(0 && 1) ?? 2", "0"}, ExpressionCase{"null ?? undefined ?? 3", "3"},
        ExpressionCase{"1 || 2 && 0", "1"}, ExpressionCase{"0 && 1 || 2 | 4", "6"},
        ExpressionCase{"null ?? 1 | 2", "3"}, ExpressionCase{"0 ?? 1 | 2", "0"},
        ExpressionCase{"(null ?? 0) || 5", "5"}, ExpressionCase{"null ?? (0 || 6)", "6"},
        ExpressionCase{"false ? 1 : true ? 3 : 4", "3"},
        ExpressionCase{"1 < 2 ? 3 + 4 : 5 * 6", "7"}, ExpressionCase{"1, 2 + 3", "5"},
        ExpressionCase{"(() => { let a, b; a = b = 1 + 2 * 3; return [a, b]; })()", "7,7"},
        ExpressionCase{"(() => { let a = 2; a *= 3 + 4; a -= 1 << 2; return a; })()", "10"}));

INSTANTIATE_TEST_SUITE_P(
    LogicalWithAssignment, ScriptExpressionValueTest,
    testing::Values(
        ExpressionCase{"(() => { let a = 5; a = 0 || 2 && 3; return a; })()", "3"},
        ExpressionCase{"(() => { let a = 5; 1 && (a = 6) || (a = 7); return a; })()", "6"},
        ExpressionCase{"(() => { let a = 5; 0 && (a = 6) || (a = 7); return a; })()", "7"},
        ExpressionCase{"(() => { let a = 1; a &&= 0 || 2; return a; })()", "2"},
        ExpressionCase{"(() => { let a = 0; a ||= 1 && 3; return a; })()", "3"},
        ExpressionCase{"(() => { let a = null; a ??= 0 && 4; return a; })()", "0"},
        ExpressionCase{"(() => { let a = 0, b = 1; a &&= b = 2; return [a, b]; })()", "0,1"},
        ExpressionCase{"(() => { let a = 1, b = 1; a ||= b = 2; return [a, b]; })()", "1,1"},
        ExpressionCase{"(() => { let a = 1, b = 1; a ??= b = 2; return [a, b]; })()", "1,1"}));

INSTANTIATE_TEST_SUITE_P(LogicalWithOptionalChain, ScriptExpressionValueTest,
                         testing::Values(ExpressionCase{"null?.a && 1 || 2", "2"},
                                         ExpressionCase{"({a: 3})?.a && 1 || 2", "1"},
                                         ExpressionCase{"1 && ({a: 3})?.a", "3"},
                                         ExpressionCase{"0 || [4]?.[0]", "4"},
                                         ExpressionCase{"null?.a.b.c ?? 5", "5"},
                                         ExpressionCase{"null?.[x()] || 6", "6"},
                                         ExpressionCase{"1 && (() => 7)?.()", "7"},
                                         ExpressionCase{"(null?.a || {b: 8})?.b", "8"},
                                         ExpressionCase{"1 ? null?.a || 9 : 0", "9"}));

INSTANTIATE_TEST_SUITE_P(
    LogicalInOtherExpressions, ScriptExpressionValueTest,
    testing::Values(ExpressionCase{"0 || 1 ? 2 && 3 : 4 || 5", "3"},
                    ExpressionCase{"[0 || 1, 2 && 3, null ?? 4]", "1,3,4"},
                    ExpressionCase{"(0 || 1, 2 && 0)", "0"},
                    ExpressionCase{"!0 && !(1 && 0)", "true"},
                    ExpressionCase{"((a = 0 || 2, b = a && 3) => [a, b])()", "2,3"},
                    ExpressionCase{"((a) => a && a + 1)(1)", "2"},
                    ExpressionCase{"`${0 || 1}${1 && 2}`", "12"},
                    ExpressionCase{"1 && function () { return 3; }() || 4", "3"}));

INSTANTIATE_TEST_SUITE_P(RegularExpressionsAndTemplates, ScriptExpressionValueTest,
                         testing::Values(ExpressionCase{"6 / /2/.source / 3", "1"},
                                         ExpressionCase{"1 < /2/.source", "true"},
                                         ExpressionCase{"'a' + /b/g.flags + 'c'", "agc"},
                                         ExpressionCase{"((a, b, g) => a /b/ g)(12, 3, 2)", "2"},
                                         ExpressionCase{"2 * `3` + `${4 * 5}`", "620"},
                                         ExpressionCase{"`${1 + 2}` == 3", "true"},
                                         ExpressionCase{"'x' in /y/ || `z` < `zz`", "true"}));

INSTANTIATE_TEST_SUITE_P(
    InOfAForLoop, ScriptExpressionValueTest,
    testing::Values(
        ExpressionCase{"(() => { for (var i = ('a' in {a: 1}); ;) { return i; } })()", "true"},
        ExpressionCase{"(() => { for (var i = [0 in [5]][0]; ;) { return i; } })()", "true"},
        ExpressionCase{"(() => { for (var i = 1 ? 0 in [5] : 2; ;) { return i; } })()", "true"},
        ExpressionCase{"(() => { for (var i = 1 + 2 * 3 < 8 | 4; ;) { return i; } })()", "5"},
        ExpressionCase{"(() => { for (var i = 0 || 1 && 2; ;) { return i; } })()", "2"},
        ExpressionCase{"(() => { for (var i = 1 && (0 in [5]); ;) { return i; } })()", "true"},
        ExpressionCase{"(() => { for (var i = null ?? (0 in [5]); ;) { return i; } })()", "true"},
        ExpressionCase{"(() => { for (var i = 3; 0 || 1 && 0 in [5];) { return i; } })()", "3"},
        ExpressionCase{"(() => { for (var key in null || {x: 1} && {y: 1}) { return key; } })()",
                       "y"},
        ExpressionCase{"(() => { for (const value of null ?? [6]) { return value; } })()", "6"},
        ExpressionCase{"(() => { for (var i = 0; 0 in [5];) { return i; } })()", "0"},
        ExpressionCase{"(() => { for (var key in 0 in [5] ? {x: 1} : {y: 1}) { return key; } })()",
                       "x"}));

INSTANTIATE_TEST_SUITE_P(
    PrivateNames, ScriptExpressionValueTest,
    testing::Values(
        ExpressionCase{"new class { #x; f(o) { return [#x in this, #x in o]; } }().f({})",
                       "true,false"},
        ExpressionCase{"new class { #x; f() { return #x in this == true; } }().f()", "true"},
        ExpressionCase{"new class { #x; f() { return 1 == #x in this; } }().f()", "true"},
        ExpressionCase{"new class { #x; f() { return #x in this & 3 | 4; } }().f()", "5"},
        ExpressionCase{"new class { #x; f() { return 4 | 3 & #x in this; } }().f()", "5"},
        ExpressionCase{"new class { #x; f() { return #x in this && 2; } }().f()", "2"},
        ExpressionCase{"new class { #x; f() { return 1 && #x in this; } }().f()", "true"},
        ExpressionCase{"new class { #x; f() { return 0 || #x in this; } }().f()", "true"},
        ExpressionCase{"new class { #x; f() { return null ?? #x in this; } }().f()", "true"},
        ExpressionCase{"new class { #x; f() { return #x in this ? 'yes' : 'no'; } }().f()", "yes"},
        ExpressionCase{"new class { #x = 6; f() { return this.#x / 2 + 1; } }().f()", "4"}));

INSTANTIATE_TEST_SUITE_P(
    OrderOfConversions, ScriptExpressionValueTest,
    testing::Values(ExpressionCase{"(() => { let log = '';"
                                   "  const n = (name) => ({valueOf() { log += name; return 1; }});"
                                   "  n('a') + n('b') * n('c'); return log; })()",
                                   "bca"},
                    ExpressionCase{
                        "(() => { let log = '';"
                        "  const n = (name) => ({valueOf() { log += name; return 1; }});"
                        "  n('a') * n('b') + n('c') < n('d') << n('e'); return log; })()",
                        "abcde"},
                    ExpressionCase{"(() => { let log = '';"
                                   "  const n = (name) => ({valueOf() { log += name; return 1; }});"
                                   "  n('a') ** n('b') ** n('c'); return log; })()",
                                   "bca"}));

class ScriptExpressionErrorTest : public ScriptExpressionTest,
                                  public testing::WithParamInterface<std::string_view> {};

TEST_P(ScriptExpressionErrorTest, IsASyntaxError) {
  EXPECT_THAT(engine->run({.code = "() => { " + std::string(GetParam()) + " };"}),
              Optional(AllOf(Field("type", &ScriptError::type, ScriptErrorType::Exception),
                             Field("message", &ScriptError::message, StartsWith("SyntaxError")))));
}

INSTANTIATE_TEST_SUITE_P(Operators, ScriptExpressionErrorTest,
                         testing::Values("1 +;", "* 1;", "1 * / 2;", "1 < ;", "1 < > 2;",
                                         "1 instanceof;", "in {};", "1 | | 2;", "2 ** -1 ** 1;"));

INSTANTIATE_TEST_SUITE_P(MixedWithNullishCoalescing, ScriptExpressionErrorTest,
                         testing::Values("a && b ?? c;", "a || b ?? c;", "a ?? b && c;",
                                         "a ?? b || c;", "a | b && c ?? d;", "a ?? b | c || d;",
                                         "a && b && c ?? d;", "a && b || c ?? d;",
                                         "a || b && c ?? d;", "a || b || c ?? d;",
                                         "a ?? b ?? c && d;"));
INSTANTIATE_TEST_SUITE_P(LogicalWithoutOperand, ScriptExpressionErrorTest,
                         testing::Values("a &&;", "a ||;", "&& a;", "|| a;", "a && || b;",
                                         "a || && b;", "a || b &&;", "a && b ||;", "a ??;", "?? a;",
                                         "a && b = 1;", "a || b = 1;", "a ?? b = 1;",
                                         "a || b => 1;", "a && b?.c = 1;"));

INSTANTIATE_TEST_SUITE_P(
    InOfAForLoop, ScriptExpressionErrorTest,
    testing::Values("for (var i = 'a' in b; ;) {}", "for (var i = 1 + 'a' in b; ;) {}",
                    "for (var i = 1 == 'a' in b; ;) {}", "for (var i = 1 ? 2 : 'a' in b; ;) {}",
                    "for (var i = 1 && 'a' in b; ;) {}", "for (var i = 1 || 'a' in b; ;) {}",
                    "for (var i = 1 || 2 && 'a' in b; ;) {}",
                    "for (var i = null ?? 'a' in b; ;) {}",
                    "class A { #x; f() { for (var i = #x in b; ;) {} } }"));

INSTANTIATE_TEST_SUITE_P(PrivateNames, ScriptExpressionErrorTest,
                         testing::Values("#x in a;", "class A { #x; f() { #x; } }",
                                         "class A { #x; f() { #x + 1; } }",
                                         "class A { #x; f(a) { 1 + #x in a; } }",
                                         "class A { #x; f(a) { a in #x in a; } }",
                                         "class A { #x; f() { #x in #x in this; } }",
                                         "class A { #x; f(a, b) { a < #x in b; } }",
                                         "class A { #x; f(a) { for (#x in a; ;) {} } }",
                                         "class A { #x; f() { (#x) in this; } }"));

// JavaScript allows this. The engine is stricter, with and without the patch.
INSTANTIATE_TEST_SUITE_P(PrivateNameBeforeTwoOperators, ScriptExpressionErrorTest,
                         testing::Values("class A { #x; f(a, b) { #x in a in b; } }"));

struct ErrorPositionCase {
  std::string_view code;
  std::string_view expected;  ///< Line and column.
};

void PrintTo(const ErrorPositionCase& param, std::ostream* os) {
  *os << testing::PrintToString(param.code);
}

class ScriptSyntaxErrorPositionTest : public ScriptExpressionTest,
                                      public testing::WithParamInterface<ErrorPositionCase> {};

TEST_P(ScriptSyntaxErrorPositionTest, IsThePositionOfTheToken) {
  EXPECT_THAT(evaluate("(() => { try { eval(`" + std::string(GetParam().code) +
                       "`); } catch (error) {"
                       "  return error.name + ' ' + /:(\\d+:\\d+)/.exec(error.stack)[1]; } })()"),
              Eq("SyntaxError " + std::string(GetParam().expected)));
}

INSTANTIATE_TEST_SUITE_P(Operators, ScriptSyntaxErrorPositionTest,
                         testing::Values(ErrorPositionCase{"1 +\n  * 2;", "2:3"},
                                         ErrorPositionCase{"1 * 2 +\n   3 <\n > 4;", "3:2"},
                                         ErrorPositionCase{"1 | 2 ^\n    ;", "2:5"},
                                         ErrorPositionCase{"-1\n ** 2;", "2:2"},
                                         ErrorPositionCase{"1 && 2 | 3\n   ?? 4;", "2:4"},
                                         ErrorPositionCase{"1 || 2 && 3\n  ?? 4;", "2:3"},
                                         ErrorPositionCase{"1 && 2 ||\n    ;", "2:5"}));

/// How deep expressions can be inside each other. Each level of parentheses used to call one
/// function for each level of binary operators.
class ScriptExpressionDepthTest : public ScriptExpressionTest {
protected:
  void SetUp() override {
    ScriptExpressionTest::SetUp();
    // The depth depends on how much stack the compiler gives each function. The numbers here are
    // known for one platform, and lie between the depths with and without the patch. The patch
    // changes the same code everywhere, so one platform is enough. Optimized builds compile the
    // engine with other options, and sanitizers make the functions need more stack.
#if !defined(__linux__) || !defined(__aarch64__) || defined(NDEBUG) ||     \
    __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(memory_sanitizer) || __has_feature(undefined_behavior_sanitizer)
    GTEST_SKIP() << "The depth is known only for builds for 64-bit ARM Linux without optimization "
                    "and sanitizers";
#endif
  }

  /// Run `1` inside of \p depth pairs of \p open and \p close. Returns the error, if there is one.
  std::string errorOfNested(std::string_view open, std::string_view close, int depth) {
    std::string code;
    for (int i = 0; i < depth; ++i) {
      code += open;
    }
    code += '1';
    for (int i = 0; i < depth; ++i) {
      code += close;
    }
    const std::optional<ScriptError> error = engine->run({.code = code});
    return error ? error->message : "";
  }
};

TEST_F(ScriptExpressionDepthTest, ParenthesesNestDeep) {
  EXPECT_THAT(errorOfNested("(", ")", 280), IsEmpty());
}

TEST_F(ScriptExpressionDepthTest, CalledFunctionExpressionsNestDeep) {
  EXPECT_THAT(errorOfNested("(function(){return ", "})()", 100), IsEmpty());
}

}  // namespace
}  // namespace donner::script
