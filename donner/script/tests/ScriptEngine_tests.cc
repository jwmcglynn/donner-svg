#include "donner/script/ScriptEngine.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

void PrintTo(const ScriptError& error, std::ostream* os) {
  *os << error.type << ": " << error.message << " (line " << error.line.value_or(0) << ")";
}

namespace {

using testing::AllOf;
using testing::AnyOf;
using testing::Eq;
using testing::Field;
using testing::Ge;
using testing::Gt;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Lt;
using testing::NotNull;
using testing::Optional;
using testing::SizeIs;

auto IsError(ScriptErrorType type) {
  return Optional(Field("type", &ScriptError::type, type));
}

auto IsException(testing::Matcher<std::string> message) {
  return Optional(AllOf(Field("type", &ScriptError::type, ScriptErrorType::Exception),
                        Field("message", &ScriptError::message, message)));
}

/// Get the value of an expression as text.
std::string Evaluate(ScriptEngine& engine, std::string_view expression) {
  const std::string code = "throw String(" + std::string(expression) + ")";
  const std::optional<ScriptError> error = engine.run({.code = code});
  return error ? error->message : "no value";
}

/// Options that end a script at the same place on every computer.
ScriptOptions FixedTimeOptions() {
  return {.limits = {.runTime = std::chrono::hours(1), .timeChecks = 1000}};
}

class ScriptEngineTest : public testing::Test {
protected:
  void SetUp() override { ASSERT_THAT(engine, NotNull()); }

  std::unique_ptr<ScriptEngine> engine = ScriptEngine::Create(FixedTimeOptions());
};

TEST_F(ScriptEngineTest, RunsModernJavaScript) {
  EXPECT_THAT(engine->run({.code = R"(
    class Point { #x; constructor(x) { this.#x = x; } get x() { return this.#x; } }
    const [first, ...rest] = [1, 2, 3].map((value) => value ** 2);
    var result = `${new Point(first).x} ${rest} ${/b+/.exec("abbc")} ${JSON.stringify({a: null})}`;
  )"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "result"), Eq(R"(1 4,9 bb {"a":null})"));
}

TEST_F(ScriptEngineTest, GlobalsStayForTheNextScript) {
  EXPECT_THAT(engine->run({.code = "var count = 1; let other = 2;"}), Eq(std::nullopt));
  EXPECT_THAT(engine->run({.code = "count += other;"}), Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "count"), Eq("3"));
}

TEST_F(ScriptEngineTest, ReportsTheExceptionWithItsLine) {
  const std::optional<ScriptError> error = engine->run({.code = "\n\nnull.property;", .line = 10});
  EXPECT_THAT(error, IsException(HasSubstr("TypeError")));
  EXPECT_THAT(error->line, Optional(12));
  EXPECT_FALSE(engine->stopped());
}

TEST_F(ScriptEngineTest, ReportsSyntaxErrors) {
  const std::optional<ScriptError> error = engine->run({.code = "var a;\nvar = 1;"});
  EXPECT_THAT(error, IsException(HasSubstr("SyntaxError")));
  EXPECT_THAT(error->line, Optional(2));
}

TEST_F(ScriptEngineTest, ReportsValuesThatAreNotErrors) {
  EXPECT_THAT(engine->run({.code = "throw 42"}), IsException(Eq("42")));
  EXPECT_THAT(engine->run({.code = "throw undefined"}), IsException(Eq("undefined")));
  EXPECT_THAT(engine->run({.code = "throw Symbol('a')"}), IsException(Eq("Unknown error")));
  EXPECT_THAT(engine->run({.code = "throw {toString() { throw 1; }}"}),
              IsException(Eq("Unknown error")));
}

TEST_F(ScriptEngineTest, LongMessagesAreCutBetweenCharacters) {
  // Each character has three bytes, and 4096 is not a multiple of three.
  const std::optional<ScriptError> error = engine->run({.code = "throw '\\u20ac'.repeat(5000)"});
  EXPECT_THAT(error, IsException(SizeIs(4095)));
}

TEST_F(ScriptEngineTest, EmptyScriptDoesNothing) {
  EXPECT_THAT(engine->run({.code = ""}), Eq(std::nullopt));
}

TEST_F(ScriptEngineTest, RunsPromiseCallbacks) {
  EXPECT_THAT(engine->run({.code = R"(
    var log = [];
    (async () => { log.push(1); await null; log.push(3); })();
    log.push(2);
  )"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "log"), Eq("1,2,3"));
}

TEST_F(ScriptEngineTest, ReportsPromisesThatNobodyHandled) {
  EXPECT_THAT(engine->run({.code = "Promise.reject('first'); Promise.reject('second');"}),
              IsException(Eq("first")));
  EXPECT_THAT(engine->run({.code = "Promise.reject('handled').catch(() => {});"}),
              Eq(std::nullopt));
}

TEST_F(ScriptEngineTest, EndlessLoopReachesTheTimeLimit) {
  EXPECT_THAT(engine->run({.code = "for (;;) {}"}), IsError(ScriptErrorType::TimeLimit));
  EXPECT_TRUE(engine->stopped());
  EXPECT_THAT(engine->memoryUsed(), Eq(0u));
  EXPECT_THAT(engine->run({.code = "1"}), IsError(ScriptErrorType::Stopped));
}

TEST_F(ScriptEngineTest, ScriptCannotCatchTheTimeLimit) {
  EXPECT_THAT(engine->run({.code = "for (;;) { try { for (;;) {} } catch {} finally {} }"}),
              IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptEngineTest, SlowRegularExpressionReachesTheTimeLimit) {
  EXPECT_THAT(engine->run({.code = "/^(a+)+$/.test('a'.repeat(50) + 'b')"}),
              IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptEngineTest, EndlessLoopInAnErrorMessageReachesTheTimeLimit) {
  EXPECT_THAT(engine->run({.code = "throw {toString() { for (;;) {} }}"}),
              IsError(ScriptErrorType::TimeLimit));
}

TEST(ScriptEngine, RealTimeLimitEndsAnEndlessLoop) {
  const auto engine = ScriptEngine::Create({.limits = {.runTime = std::chrono::milliseconds(20)}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = "for (;;) {}"}), IsError(ScriptErrorType::TimeLimit));
}

/// Runs scripts with a clock that only moves when the test or the function `pause` moves it.
class ScriptPauseTest : public testing::Test {
protected:
  using Milliseconds = std::chrono::milliseconds;

  void SetUp() override {
    ASSERT_THAT(engine, NotNull());
    ASSERT_THAT(engine->call([this](JSContext* context) { return addPause(context); }),
                Eq(std::nullopt));
  }

  /// Define `pause(milliseconds)`. It stands for a slow DOM function, or for a pause of the
  /// computer: the engine checks the time before and after it.
  bool addPause(JSContext* context) {
    JS_SetContextOpaque(context, this);
    const JSValue global = JS_GetGlobalObject(context);
    const int result =
        JS_SetPropertyStr(context, global, "pause", JS_NewCFunction(context, &Pause, "pause", 1));
    JS_FreeValue(context, global);
    return result >= 0;
  }

  static JSValue Pause(JSContext* context, JSValueConst, int, JSValueConst* arguments) {
    auto& self = *static_cast<ScriptPauseTest*>(JS_GetContextOpaque(context));
    std::int32_t milliseconds = 0;
    if (JS_ToInt32(context, &milliseconds, arguments[0]) < 0) {
      return JS_EXCEPTION;
    }
    if (self.engine->checkLimits()) {
      self.now += Milliseconds(milliseconds);
      self.engine->checkLimits();
    }
    return JS_UNDEFINED;
  }

  /// Run a script and return how much time it took.
  Milliseconds timeOf(std::string_view code) {
    const auto start = now;
    error = engine->run({.code = code});
    return std::chrono::duration_cast<Milliseconds>(now - start);
  }

  std::chrono::steady_clock::time_point now;
  std::chrono::steady_clock::duration timeOfACheck{0};  ///< Added each time the engine asks.
  std::optional<ScriptError> error;                     ///< Result of the last \ref timeOf.
  std::unique_ptr<ScriptEngine> engine =
      ScriptEngine::Create({.limitClock = [this] { return now += timeOfACheck; }});
};

TEST_F(ScriptPauseTest, APauseDoesNotStopAScript) {
  EXPECT_EQ(timeOf("pause(500)"), Milliseconds(500));
  EXPECT_THAT(error, Eq(std::nullopt));
  EXPECT_THAT(engine->run({.code = "1"}), Eq(std::nullopt)) << "The next script runs too";
}

TEST_F(ScriptPauseTest, AnEndlessScriptStopsAfterTheRunTime) {
  timeOfACheck = Milliseconds(1);
  EXPECT_THAT(timeOf("for (;;) {}"), AllOf(Ge(Milliseconds(100)), Lt(Milliseconds(110))));
  EXPECT_THAT(error, IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptPauseTest, AnEndlessScriptWithSlowFunctionsStopsWhenTheAllowanceIsUsedUp) {
  // Two calls use the allowance of 1 s. The third one has nothing left, so it counts in full.
  EXPECT_EQ(timeOf("for (;;) pause(500)"), Milliseconds(1500));
  EXPECT_THAT(error, IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptPauseTest, APauseLongerThanTheAllowanceStopsAScript) {
  timeOf("pause(1099)");
  EXPECT_THAT(error, Eq(std::nullopt));
  now += std::chrono::hours(1);
  timeOf("pause(1100)");
  EXPECT_THAT(error, IsError(ScriptErrorType::TimeLimit))
      << "The allowance fills up, but never holds more than 1 s";
}

TEST_F(ScriptPauseTest, ScriptsThatStayBelowTheLimitShareOneAllowance) {
  timeOf("pause(1010)");
  ASSERT_THAT(error, Eq(std::nullopt)) << "This uses up the allowance";

  timeOf("for (let i = 0; i < 5; ++i) pause(18)");
  EXPECT_THAT(error, Eq(std::nullopt)) << "90 ms are below the limit";
  timeOf("for (let i = 0; i < 6; ++i) pause(18)");
  EXPECT_THAT(error, IsError(ScriptErrorType::TimeLimit)) << "Each slow function counts in full";
}

TEST_F(ScriptPauseTest, WithoutPauseTimeAllRealTimeCounts) {
  engine = ScriptEngine::Create(
      {.limits = {.pauseTime = Milliseconds(0)}, .limitClock = [this] { return now; }});
  ASSERT_NO_FATAL_FAILURE(SetUp());
  timeOf("pause(99)");
  EXPECT_THAT(error, Eq(std::nullopt));
  timeOf("pause(100)");
  EXPECT_THAT(error, IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptPauseTest, CallsInOneScopeShareTheRunTime) {
  const auto work = [this](JSContext*) {
    for (int i = 0; i < 6; ++i) {
      now += Milliseconds(10);
      engine->checkLimits();
    }
    return true;
  };
  const auto scope = std::make_shared<const std::atomic<bool>>(false);
  EXPECT_THAT(engine->call(work, scope), Eq(std::nullopt));
  EXPECT_THAT(engine->call(work), Eq(std::nullopt)) << "Without a scope, a call has its own time";
  EXPECT_THAT(engine->call(work, scope), IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptPauseTest, TheAllowanceFillsUpSlowly) {
  timeOf("pause(1010)");
  ASSERT_THAT(error, Eq(std::nullopt)) << "This uses up the allowance";

  now += std::chrono::seconds(20);
  timeOf("pause(250)");
  EXPECT_THAT(error, Eq(std::nullopt)) << "20 s give 200 ms back";
  now += std::chrono::seconds(1);
  timeOf("pause(250)");
  EXPECT_THAT(error, IsError(ScriptErrorType::TimeLimit)) << "1 s gives only 10 ms back";
}

/// Each script spends its time in a built-in function, or in an operator that is slow for its
/// operands. Everything else in the script needs far fewer checks than the limit, so the script
/// reaches it only if the slow part checks the time. Otherwise it succeeds, or runs into the
/// timeout of the test.
class ScriptBuiltInTimeTest : public testing::TestWithParam<std::string_view> {};

TEST_P(ScriptBuiltInTimeTest, ReachesTheTimeLimit) {
  const auto engine =
      ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1), .timeChecks = 1000}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = GetParam()}), IsError(ScriptErrorType::TimeLimit));
  EXPECT_TRUE(engine->stopped());
}

INSTANTIATE_TEST_SUITE_P(
    Arrays, ScriptBuiltInTimeTest,
    testing::Values("Array.prototype.reverse.call({length: 2 ** 53 - 1});",
                    "Array.prototype.shift.call({length: 2 ** 53 - 1});",
                    "Array.prototype.copyWithin.call({length: 2 ** 53 - 1}, 0, 1);",
                    "Array.prototype.join.call({length: 2 ** 53 - 1});",
                    "Array.prototype.flat.call({length: 2 ** 53 - 1});",
                    "const list = []; list.length = 2 ** 32 - 1; list.sort();",
                    "const list = []; list.length = 2 ** 32 - 1; list.slice(0);",
                    "const list = []; list.length = 2 ** 32 - 1; list.concat(1);",
                    "const list = []; list.length = 2 ** 32 - 1; JSON.stringify(list);",
                    "const list = Array(1e5).fill('a'.repeat(4e6)); list.sort();",
                    "const list = Array(1e4).fill(1); for (;;) ({...list});",
                    "Array(1e5).fill('a'.repeat(4e4) + 'b').indexOf('a'.repeat(4e4) + 'c');",
                    "Array(1e5).fill('a'.repeat(4e4) + 'b').includes('a'.repeat(4e4) + 'c');",
                    "Array(1e5).fill('a'.repeat(4e4) + 'b').lastIndexOf('a'.repeat(4e4) + 'c');",
                    "const all = {}; for (let i = 0; i < 1000; ++i) all['k' + i] = 1;"
                    "eval('for (const key in all) break;'.repeat(4e3));",
                    "String.raw({raw: {length: 2 ** 53 - 1}});"));

/// These get one value after another from a built-in iterator, without a call of a script function.
INSTANTIATE_TEST_SUITE_P(
    Iterators, ScriptBuiltInTimeTest,
    testing::Values("[].keys.call({length: 2 ** 32 - 1}).drop(Infinity).next();",
                    "[].keys.call({length: 2 ** 32 - 1}).includes(0, Infinity);",
                    "Math.sumPrecise([].keys.call({length: 2 ** 32 - 1}));",
                    "const all = {length: 2 ** 32 - 1, [Symbol.iterator]: [].keys};"
                    "Iterator.concat(all, all).drop(Infinity).next();",
                    "new Set([-1]).intersection({size: 0, has: () => true, "
                    "keys: () => [].keys.call({length: 2 ** 32 - 1})});",
                    "new Set([-1]).difference({size: 0, has: () => true, "
                    "keys: () => [].keys.call({length: 2 ** 32 - 1})});",
                    "new Set([-1]).isDisjointFrom({size: 0, has: () => true, "
                    "keys: () => [].keys.call({length: 2 ** 32 - 1})});"));

/// A match counts as a call, and each of its steps counts too. The patterns are short, because the
/// compiler for patterns also checks the limit.
INSTANTIATE_TEST_SUITE_P(
    ShortMatches, ScriptBuiltInTimeTest,
    testing::Values("'a'.repeat(2e5).replace(/(?=a+)a/g, '');",
                    "'a'.repeat(4e6).replace(/a{900}b|a/g, '');",
                    "'a'.repeat(4e6).replace(/a/g, '');",
                    "const short = /a{900}b/y; short.exec = 0; const all = /a/;"
                    "all.constructor = {[Symbol.species]: function () { return short; }};"
                    "all[Symbol.split]('a'.repeat(4e6));"));

INSTANTIATE_TEST_SUITE_P(
    TextAndNumbers, ScriptBuiltInTimeTest,
    testing::Values("'a'.repeat(4e6).includes('a'.repeat(2e6) + 'b');",
                    "'a'.repeat(4e6).indexOf('a'.repeat(2e6) + 'b');",
                    "'a'.repeat(4e6).lastIndexOf('a'.repeat(2e6) + 'b');",
                    "'a'.repeat(4e6).split('a'.repeat(2e6) + 'b');",
                    "'a'.repeat(4e6).replaceAll('a'.repeat(2e6) + 'b', '');",
                    "Math.max(...Array(6e4).fill('1'.repeat(4e4)));",
                    "Math.hypot(...Array(6e4).fill('1'.repeat(4e4)));",
                    "String.fromCharCode(...Array(6e4).fill(' '.repeat(4e4)));",
                    "'a'.replace(/(?<x>b)?a/, '$<'.repeat(2e5));",
                    "''.concat.call(1, ...Array(6e4).fill('a'.repeat(3000)));",
                    "const number = (1n << 16000n) - 1n; for (;;) number * number;",
                    "const a = (1n << 32000n) - 1n, b = (1n << 16000n) - 1n; for (;;) a % b;",
                    "const number = (1n << 16000n) - 1n; for (;;) `${number}`;"));

/// Many statements in a row, with no loop or call between them.
INSTANTIATE_TEST_SUITE_P(
    Operators, ScriptBuiltInTimeTest,
    testing::Values("let a = 'a', b = 'a'; for (let i = 0; i < 20; ++i) { a += a; b += b; } "
                    "eval('a == b;'.repeat(4e4));",
                    "let a = 'a', b = 'a'; for (let i = 0; i < 20; ++i) { a += a; b += b; } "
                    "eval('a === b;'.repeat(4e4));",
                    "let a = 'a', b = 'a'; for (let i = 0; i < 20; ++i) { a += a; b += b; } "
                    "eval('a < b;'.repeat(4e4));",
                    "const text = '1'.repeat(4e4); eval('+text;'.repeat(4e4));",
                    "const text = '1'.repeat(4e4); eval('text - 0;'.repeat(4e4));",
                    "const text = '1'.repeat(4e4); eval('text >>> 0;'.repeat(4e4));",
                    "const text = '1'.repeat(4e4); eval('text & 0;'.repeat(4e4));",
                    "const text = '9'.repeat(5000); eval('text == 1n;'.repeat(4e4));"));

/// Each access follows a chain of 20000 prototypes to its end.
class ScriptPrototypeChainTimeTest : public testing::TestWithParam<std::string_view> {};

TEST_P(ScriptPrototypeChainTimeTest, ReachesTheTimeLimit) {
  const auto engine =
      ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1), .timeChecks = 1000}});
  ASSERT_THAT(engine, NotNull());
  // A call of a built-in function counts as many instructions, so this uses none.
  ASSERT_THAT(engine->run({.code = "var o = {}, x = 1; function f() {} "
                                   "for (let i = 0; i < 2e4; ++i) { f.prototype = o; o = new f; } "
                                   "f.prototype = {};"}),
              Eq(std::nullopt));
  EXPECT_THAT(engine->run({.code = GetParam()}), IsError(ScriptErrorType::TimeLimit));
}

INSTANTIATE_TEST_SUITE_P(
    ScriptEngine, ScriptPrototypeChainTimeTest,
    testing::Values("eval('o.x;'.repeat(4e3));", "eval('o.length;'.repeat(4e3));",
                    "eval('o[\"x\"];'.repeat(4e3));", "eval('\"x\" in o;'.repeat(4e3));",
                    "eval('o.x = 1; delete o.x;'.repeat(4e3));",
                    "eval('({__proto__: o});'.repeat(4e3));",
                    "eval('with (o) {' + 'x;'.repeat(4e3) + '}');",
                    "eval('o instanceof f;'.repeat(4e3));", "[].concat(...Array(2e3).fill(o));",
                    "const all = {}; for (let i = 0; i < 2e3; ++i) all['k' + i] = o; "
                    "Object.defineProperties({}, all);",
                    "const list = Array(2e3).fill(1); Object.setPrototypeOf(list, o); "
                    "for (const key in list) list.length = 0;",
                    "const pattern = /a/; "
                    "pattern.exec = () => ({0: 'a', index: 0, length: 1, groups: o}); "
                    "'a'.replace(pattern, '$<x>'.repeat(2e3));"));

INSTANTIATE_TEST_SUITE_P(
    LargeOperands, ScriptBuiltInTimeTest,
    testing::Values(
        "const list = []; for (let i = 0; i < 4e4; ++i) list[i * 7 + 1] = 1; "
        "eval('list.length = 2e9; list.length = 1e9;'.repeat(4e3));",
        "const text = '\\u0101'.repeat(1e5); eval('({[text + \"b\"]: 1});'.repeat(4e3));"));

INSTANTIATE_TEST_SUITE_P(
    Parsers, ScriptBuiltInTimeTest,
    testing::Values(
        "const code = '1+'.repeat(1e3) + '1'; for (;;) eval(code);",
        // The parser looks ahead here and ignores errors that it meets.
        "const code = '('.repeat(1e5); for (;;) { try { eval(code); } catch {} }",
        "const text = '[' + '1,'.repeat(1e4) + '1]'; for (;;) JSON.parse(text);",
        "let declare = '', use = ''; for (let i = 0; i < 1e4; ++i) { declare += 'var v' + i + ';'; "
        "use += 'v' + i + ';'; } "
        "eval('function f() {' + declare + 'return () => () => () => {' + use + '}}');",
        "new RegExp('\\\\p{L}'.repeat(1e5), 'iu');",
        "new RegExp('[' + '\\\\p{L}'.repeat(1e5) + ']', 'iv');",
        "new RegExp('[' + '\\\\p{RGI_Emoji_Flag_Sequence}'.repeat(3e4) + ']', 'v');",
        "new RegExp('^(a{20000})(?:' + '\\\\1b|'.repeat(200) + 'c)').test('a'.repeat(4e4));",
        "eval('(' + Array.from({length: 6e4}, (_, i) => 'a' + i) + ') => 1');",
        "eval('function f() {' + 'for (;;) break;'.repeat(6e4) + '}');",
        // Each function has to pass every variable on to the innermost one.
        "eval('function f() { var ' + Array.from({length: 2e3}, (_, i) => 'a' + i) + ';' + "
        "'(() => {'.repeat(40) + 'eval(\"\")' + '})'.repeat(40) + '}');"));

INSTANTIATE_TEST_SUITE_P(StackTraces, ScriptBuiltInTimeTest,
                         testing::Values("const f = n => n ? f(n - 1) : "
                                         "eval('new Error;'.repeat(4e3)); f(70);"));

class ScriptParserTimeTest : public testing::TestWithParam<std::string_view> {};

/// The time limit ends the script at each check of the parser once. The parser then has to release
/// what it made so far.
TEST_P(ScriptParserTimeTest, TheTimeLimitCanEndTheParserAnywhere) {
  int endedCount = 0;
  for (;; ++endedCount) {
    const auto engine =
        ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1),
                                         .timeChecks = static_cast<std::uint64_t>(endedCount)}});
    ASSERT_THAT(engine, NotNull());
    const std::optional<ScriptError> error = engine->run({.code = std::string(GetParam())});
    if (error == std::nullopt) {
      break;
    }
    ASSERT_THAT(error, IsError(ScriptErrorType::TimeLimit));
  }
  EXPECT_THAT(endedCount, Gt(30));
}

INSTANTIATE_TEST_SUITE_P(Scripts, ScriptParserTimeTest,
                         testing::Values("eval('function f() { \"first\"; \"second\";' + "
                                         "'for (;;) break;'.repeat(2e3) + '}');"));

class ScriptParserStepTest : public testing::TestWithParam<std::string_view> {};

/// Loops that end normally. A round of the first loop takes 5 steps of the engine, and one of the
/// second loop takes 12.
std::string Loops(int firstRounds, int secondRounds) {
  return "{ let k = " + std::to_string(firstRounds) + "; while (k--); } for (let i = 0; i < " +
         std::to_string(secondRounds) + "; ++i); ";
}

/// Runs \ref Loops and then \p script with a limit of \p timeChecks checks.
std::optional<ScriptError> RunAfterLoops(int firstRounds, int secondRounds, std::string_view script,
                                         std::uint64_t timeChecks) {
  const auto engine = ScriptEngine::Create(
      {.limits = {.runTime = std::chrono::hours(1), .timeChecks = timeChecks}});
  EXPECT_THAT(engine, NotNull());
  return engine->run({.code = Loops(firstRounds, secondRounds) + std::string(script)});
}

/// A script checks the time only at each 1000th step, so a script that repeats itself can miss a
/// step each time. Here the first check ends the script, and the loops move it over each step.
TEST_P(ScriptParserStepTest, TheTimeLimitCanEndTheParserAtEachStep) {
  constexpr int kFirstRounds = 199;
  constexpr int kSecondRounds = 4;
  // The engine checks the time twice after a script. So with this limit, a script that ends
  // normally has made no check itself.
  constexpr std::uint64_t kChecksAfterScript = 2;
  EXPECT_THAT(RunAfterLoops(0, kSecondRounds, GetParam(), kChecksAfterScript), Eq(std::nullopt));
  EXPECT_THAT(RunAfterLoops(kFirstRounds, kSecondRounds, "", kChecksAfterScript),
              IsError(ScriptErrorType::TimeLimit));

  for (int first = 0; first <= kFirstRounds; ++first) {
    for (int second = 0; second <= kSecondRounds; ++second) {
      ASSERT_THAT(RunAfterLoops(first, second, GetParam(), 0), IsError(ScriptErrorType::TimeLimit));
    }
  }
}

INSTANTIATE_TEST_SUITE_P(
    Scripts, ScriptParserStepTest,
    testing::Values("eval('function f() { \"first\"; \"second\"; for (;;) break; }');",
                    // Functions inside of eval that use a name from outside of it.
                    "(() => { let x = 1; eval('() => x;'); })();",
                    "(() => { let x = 1; eval('() => { x = 2; return typeof x; };'); })();",
                    "class A { #p = 1; f() { eval('() => this.#p;'); } } new A().f();"));

/// Code with many brackets. The parser looks ahead at each of them.
constexpr std::string_view kCodeWithBrackets =
    "(a, [b, {c}]) => { for (const [d, e] of [[1, 2]]) f(d, e)[0]; ({g: [h]} = i); };"
    "function j({k}, l = (m)) {} var {n, o: [p]} = q; (`r${[s]}`)(t); async (u) => (v, [u]);";

/// Compiles \p code, and runs it without \c JS_EVAL_FLAG_COMPILE_ONLY in \p flags. Returns whether
/// that succeeded. If not, the error is pending.
bool EvaluateCode(JSContext* context, std::string_view code, int flags = 0) {
  std::vector<char> source(code.begin(), code.end());
  source.push_back('\0');  // The engine needs it after the code.
  const JSValue result =
      JS_Eval(context, source.data(), code.size(), "script", JS_EVAL_TYPE_GLOBAL | flags);
  const bool succeeded = !JS_IsException(result);
  JS_FreeValue(context, result);
  return succeeded;
}

/// Whether the pending error is one that no script can catch. It stays pending.
bool HasErrorOfALimit(JSContext* context) {
  const JSValue error = JS_GetException(context);
  const bool isErrorOfALimit = JS_IsUncatchableError(error);
  JS_Throw(context, error);
  return isErrorOfALimit;
}

class ScriptParserLookAheadTest : public testing::TestWithParam<std::string_view> {};

/// @test The parser can reach the time limit while it looks ahead at a bracket. It then has to keep
/// that error, in place of a syntax error for correct code. The loops move the first check over
/// each step of the code.
TEST_P(ScriptParserLookAheadTest, TheErrorOfTheTimeLimitStays) {
  int endedCount = 0;
  int replacedCount = 0;
  for (int loops = 0; loops < 1000; ++loops) {
    const auto engine =
        ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1), .timeChecks = 0}});
    ASSERT_THAT(engine, NotNull());
    const std::optional<ScriptError> error = engine->call([&](JSContext* context) {
      if (!EvaluateCode(context, Loops(loops / 5, loops % 5))) {
        return false;
      }
      if (EvaluateCode(context, GetParam(), JS_EVAL_FLAG_COMPILE_ONLY)) {
        return true;
      }
      ++endedCount;
      replacedCount += HasErrorOfALimit(context) ? 0 : 1;
      return false;
    });
    ASSERT_THAT(error, IsError(ScriptErrorType::TimeLimit));
  }
  EXPECT_THAT(endedCount, Gt(5));
  EXPECT_THAT(replacedCount, Eq(0)) << "of " << endedCount;
}

INSTANTIATE_TEST_SUITE_P(Scripts, ScriptParserLookAheadTest,
                         testing::Values(kCodeWithBrackets, "(y)/=2", "(y)/z/2"));

/// Stops the engine at one of its checks, and at each check after that.
struct StopAtCheck {
  int checksBefore;      ///< Number of checks that do not stop the engine.
  bool stopped = false;  ///< Whether the engine was stopped.

  static int Check(JSContext* context, void* opaque) {
    auto* const self = static_cast<StopAtCheck*>(opaque);
    if (self->checksBefore == 0) {
      self->stopped = true;
      return 1;
    }
    --self->checksBefore;
    // Else the engine makes its next check after 1000 steps.
    JS_RequestInterrupt(JS_GetRuntime(context));
    return 0;
  }
};

class ScriptParserStopTest : public testing::TestWithParam<std::string_view> {};

/// @test The parser keeps the error of the time limit at each token where it can be stopped.
TEST_P(ScriptParserStopTest, TheErrorStaysAtEachToken) {
  const auto engine = ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  int check = 0;
  std::vector<int> checksWithAnotherError;
  EXPECT_THAT(engine->call([&](JSContext* context) {
    JSRuntime* const runtime = JS_GetRuntime(context);
    for (;; ++check) {
      StopAtCheck stop{.checksBefore = check};
      JS_SetInterruptHandler(runtime, &StopAtCheck::Check, &stop);
      JS_RequestInterrupt(runtime);
      const bool succeeded = EvaluateCode(context, GetParam(), JS_EVAL_FLAG_COMPILE_ONLY);
      JS_SetInterruptHandler(runtime, nullptr, nullptr);
      if (!stop.stopped) {
        return succeeded;
      }
      if (succeeded || !HasErrorOfALimit(context)) {
        checksWithAnotherError.push_back(check);
      }
      JS_FreeValue(context, JS_GetException(context));
    }
  }),
              Eq(std::nullopt));
  EXPECT_THAT(check, Gt(5));
  EXPECT_THAT(checksWithAnotherError, IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Scripts, ScriptParserStopTest,
                         testing::Values(kCodeWithBrackets, "(y)/=2", "(y)/z/2", "({a: b} = c);",
                                         "for ([a] of b);", "for (let {a} of [b]);",
                                         "for (var i = (0); i < (1); ++i);", "(`a${(b)}c`)/d/e;",
                                         "class A { static { (a); } [b] = (c) => c; }",
                                         "async (a, [b] = c) => a;", "function f() { 'a'; (b); }",
                                         "var {a, ...b} = c, [d = (e)] = f;"));

TEST_F(ScriptEngineTest, StackTraceCutsLongFunctionNames) {
  EXPECT_THAT(engine->run({.code = "const f = () => null.x;"
                                   "Object.defineProperty(f, 'name', {value: 'a'.repeat(1e5)});"
                                   "var length; try { f(); } catch (e) { length = e.stack.length; }"
                                   "var isShort = length > 1000 && length < 2000;"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "isShort"), Eq("true"));
}

TEST(ScriptEngine, NormalizesManyCombiningMarks) {
  const auto engine = ScriptEngine::Create(
      {.limits = {.memoryBytes = 256 * 1024 * 1024, .runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(Evaluate(*engine, "'\\u0301\\u0316'.repeat(1e6).normalize('NFD').length"),
              Eq("2000000"));
}

/// The engine can go past its memory limit until the next check, so a function that allocates
/// memory in a loop has to check.
TEST(ScriptEngine, SplittingTextIntoCharactersChecksTheLimits) {
  const auto engine = ScriptEngine::Create(
      {.limits = {
           .memoryBytes = 256 * 1024 * 1024, .runTime = std::chrono::hours(1), .timeChecks = 500}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = "'a'.repeat(1e6).split('');"}),
              IsError(ScriptErrorType::TimeLimit));
}

/// Each script makes long text in a few steps. The engine has to check the limits each time that
/// the text grows, because the memory for it is not refused.
class ScriptLongTextTest : public testing::TestWithParam<std::string_view> {};

TEST_P(ScriptLongTextTest, ChecksTheLimits) {
  const auto engine = ScriptEngine::Create(
      {.limits = {
           .memoryBytes = 256 * 1024 * 1024, .runTime = std::chrono::hours(1), .timeChecks = 4}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = GetParam()}), IsError(ScriptErrorType::TimeLimit));
}

INSTANTIATE_TEST_SUITE_P(
    Scripts, ScriptLongTextTest,
    testing::Values("JSON.stringify('\\x01'.repeat(5e6));",
                    "'\\ufdfa'.repeat(1e6).normalize('NFKD');",
                    "let text = 'a'.repeat(1e6) + 'b'; for (let i = 0; i < 5; ++i) text += text; "
                    "[text, text].join();"));

/// Each `break` leaves a scope with many variables that a function uses, so the compiler makes far
/// more code than the script has.
TEST(ScriptEngine, LeavingALargeScopeManyTimesChecksTheLimits) {
  const auto engine = ScriptEngine::Create({.limits = {.memoryBytes = 256 * 1024 * 1024,
                                                       .runTime = std::chrono::hours(1),
                                                       .timeChecks = 1000}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(
      engine->run({.code = "const names = Array.from({length: 1e3}, (_, i) => 'a' + i);"
                           "eval('function f() { for (;;) { let ' + names + '; () => ' + "
                           "names.join('+') + ';' + 'if ([]) break;'.repeat(3e3) + '} }');"}),
      IsError(ScriptErrorType::TimeLimit));
}

TEST(ScriptEngine, TimeLimitAlsoAppliesToAScriptThatTheEngineNeverChecks) {
  const auto engine = ScriptEngine::Create({.limits = {.timeChecks = 0}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = "1;"}), IsError(ScriptErrorType::TimeLimit));
}

TEST(ScriptEngine, SortsCombiningMarksByClassAndKeepsTheirOrder) {
  const auto engine = ScriptEngine::Create();
  ASSERT_THAT(engine, NotNull());
  // The classes are 230 for U+0301 and U+0300, 220 for U+0316, and 0 for the letters.
  EXPECT_THAT(Evaluate(*engine,
                       "Array.from('a\\u0301\\u0316\\u0300b\\u0300\\u0301'.normalize('NFD'), "
                       "(c) => c.charCodeAt(0).toString(16)).join()"),
              Eq("61,316,301,300,62,300,301"));
}

TEST(ScriptEngine, ManySetsWithTheSameWeakKeyAreFreed) {
  const auto engine = ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = R"(
      let key = {};
      let sets = Array.from({length: 5}, () => new WeakSet([key]));
      const map = new WeakMap([[key, 'value']]);
      sets[2].delete(key);
      sets[0].delete(key);
      map.delete(key);
      sets[4].delete(key);
      map.set(key, 'again');
      sets[2].add(key);)"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "sets.map(set => set.has(key)).join() + ' ' + map.get(key)"),
              Eq("false,true,true,true,false again"));
  // The sets are freed before the key, and the key before the map.
  EXPECT_THAT(engine->run({.code = "sets = null; map.set({}, 'other'); key = null;"}),
              Eq(std::nullopt));
  EXPECT_THAT(engine->run({.code = "sets = Array.from({length: 20000}, () => new WeakSet([map]));"
                                   "sets = null;"}),
              Eq(std::nullopt));
}

/// @test The parser looks ahead at brackets. If it reaches the stack limit there, a script gets the
/// error of the stack, and not a syntax error for code that is correct.
TEST(ScriptStackTest, NestedCodeNeverGetsASyntaxErrorAtTheLimit) {
  const auto engine = ScriptEngine::Create(
      {.limits = {.memoryBytes = 256 * 1024 * 1024, .runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  // The number of variables moves the start of the parser in small steps.
  ASSERT_THAT(engine->run({.code = R"js(
    const nested = [
      '(' + '{a:'.repeat(9999) + '1' + '}'.repeat(9999) + ')',
      'function f(){'.repeat(9999) + '}'.repeat(9999),
      '['.repeat(9999) + ']'.repeat(9999),
      '('.repeat(9999) + '7' + ')'.repeat(9999),
      '(a = '.repeat(9999) + '7' + ') => a'.repeat(9999)];
    const small = ['[]\n7', '(0)\n7', '({a: 7}).a', '((p) => p)(7)', 'async (p) => p, 7',
      '(([p], {q}) => p + q)([3], {q: 4})', 'for (const [p] of [[7]]) p',
      'for (let i = 0; i < 1; i++) 7', '(function(p = 7) { return p; })()',
      'var x; [x] = [7]; x', 'var {m: [q]} = {m: [7]}; q',
      'var n = 7, g = () => { n = 8; }; (0)\ng;\nn'];
    const results = new Set();
    const add = (code) => {
      let result;
      try { result = String((0, eval)(code)); } catch (error) { result = String(error); }
      results.add(result);
    };
    let left = 0;
    const checkSmall = () => { if (left-- > 0) small.forEach(add); };
    for (let count = 0; count < 160; count += 4) {
      const variables = 'let v' + Array.from({length: count}, (_, i) => ', v' + i).join('') + ';';
      const start = new Function('add', 'code', variables + 'add(code);');
      nested.forEach((code) => start(add, code));
      left = 12;
      const down = new Function('check', variables + 'const down = () => {' + variables +
                                'try { down(); } catch {} check(); }; return down;')(checkSmall);
      try { down(); } catch {}
    }
  )js"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "[...results].sort().join('; ')"),
              Eq("7; RangeError: Maximum call stack size exceeded"));
}

/// Each script makes a long chain of objects, and then the engine follows it. With a level of
/// recursion for each link, it would need more than the stack of any thread. Whether the script
/// gets an exception depends on the compiler, which can turn some recursions into loops.
class ScriptLongChainTest : public testing::TestWithParam<std::string_view> {};

TEST_P(ScriptLongChainTest, DoesNotOverflowTheStack) {
  const auto engine = ScriptEngine::Create(
      {.limits = {.memoryBytes = 256 * 1024 * 1024, .runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = GetParam()}),
              AnyOf(Eq(std::nullopt), IsException(HasSubstr("call stack size exceeded"))));
  EXPECT_FALSE(engine->stopped());
  EXPECT_THAT(Evaluate(*engine, "[1, 2, 3].values().map(x => 2 * x).drop(1).toArray()"), Eq("4,6"));
}

INSTANTIATE_TEST_SUITE_P(WeakKeys, ScriptLongChainTest,
                         testing::Values("const map = new WeakMap(); let last = Symbol();"
                                         "for (let i = 0; i < 300000; ++i) {"
                                         "  const key = Symbol(); map.set(key, last); last = key;"
                                         "}"
                                         "last = null;"));

INSTANTIATE_TEST_SUITE_P(
    IteratorHelpers, ScriptLongChainTest,
    testing::Values("let it = [1].values(); for (let i = 0; i < 200000; ++i) it = it.take(1);"
                    "it.next();",
                    "let it = [1].values(); for (let i = 0; i < 200000; ++i) it = it.map(x => x);"
                    "it.next();"));

INSTANTIATE_TEST_SUITE_P(
    BoundFunctions, ScriptLongChainTest,
    testing::Values("const bind = Function.prototype.bind;"
                    "let f = Object.setPrototypeOf(function () {}, null);"
                    "for (let i = 0; i < 200000; ++i) { delete f.name; f = bind.call(f, null); }"
                    "({}) instanceof f;",
                    "const bind = Function.prototype.bind;"
                    "let f = Object.setPrototypeOf(function () {}, null);"
                    "for (let i = 0; i < 200000; ++i) { delete f.name; f = bind.call(f, null); }"
                    "Reflect.construct(Map, [], f);"));

TEST_F(ScriptEngineTest, ErrorTextThatHandlesItsOwnPromiseIsReported) {
  EXPECT_THAT(engine->run({.code = "let done = false; const promise = Promise.reject({toString() {"
                                   "  promise.catch(() => { done = true; }); return 'text'; }});"}),
              IsException(Eq("text")));
  // The callback belongs to the same run.
  EXPECT_THAT(Evaluate(*engine, "done"), Eq("true"));
}

TEST_F(ScriptEngineTest, ErrorTextThatRejectsAnotherPromiseDoesNotAffectTheNextScript) {
  EXPECT_THAT(engine->run({.code = "Promise.reject({toString() { Promise.reject('second'); "
                                   "return 'first'; }});"}),
              IsException(Eq("first")));
  EXPECT_THAT(Evaluate(*engine, "1"), Eq("1"));
}

TEST_F(ScriptEngineTest, ErrorTextThatNeedsTooMuchMemoryReachesTheLimit) {
  EXPECT_THAT(engine->run({.code = "Promise.reject({toString() { return 'a'.repeat(1e8); }});"}),
              IsError(ScriptErrorType::MemoryLimit));
  EXPECT_TRUE(engine->stopped());
}

TEST_F(ScriptEngineTest, IntegerThatIsTooLargeIsAnException) {
  EXPECT_THAT(engine->run({.code = "1n << 100000n;"}), IsException(HasSubstr("RangeError")));
  EXPECT_THAT(Evaluate(*engine, "2n ** 200n"),
              Eq("1606938044258990275541962092341162602522202993782792835301376"));
}

TEST(ScriptEngine, EndlessPromiseCallbacksReachTheJobLimit) {
  const auto engine = ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = "const next = () => Promise.resolve().then(next); next();"}),
              IsError(ScriptErrorType::PendingJobLimit));
  EXPECT_TRUE(engine->stopped());
}

/// Each script needs too much memory in a different way.
class ScriptMemoryTest : public testing::TestWithParam<std::string_view> {};

TEST_P(ScriptMemoryTest, ReachesTheMemoryLimit) {
  const auto engine = ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1)}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = GetParam()}), IsError(ScriptErrorType::MemoryLimit));
  EXPECT_TRUE(engine->stopped());
  EXPECT_THAT(engine->memoryUsed(), Eq(0u));
}

INSTANTIATE_TEST_SUITE_P(
    Scripts, ScriptMemoryTest,
    testing::Values("const list = []; for (;;) list.push({});",
                    "let text = 'a'; for (;;) text = JSON.stringify(text + text);",
                    "new Array(1e7).fill(0);",
                    "const map = new Map(); for (let i = 0;; ++i) map.set(i, [i]);",
                    // The script must not get away with handling the error.
                    "for (;;) { try { const list = []; for (;;) list.push([]); } catch {} }",
                    "try { 'a'.repeat(1e8); } catch {}"));

/// These scripts reach the memory limit at many different points, and each time the engine has to
/// end them safely. The tests of ScriptHeap check that small requests past the limit succeed,
/// because this test can pass without that.
class ScriptMemoryLimitAnywhereTest : public testing::TestWithParam<std::string_view> {};

TEST_P(ScriptMemoryLimitAnywhereTest, EndsTheScript) {
  constexpr std::size_t kStep = 509;
  std::size_t memory = 0;
  std::unique_ptr<ScriptEngine> engine;
  while (engine == nullptr) {
    memory += kStep;
    engine = ScriptEngine::Create({.limits = {.memoryBytes = memory}});
  }
  int endedCount = 0;
  while (engine->run({.code = GetParam()}) != std::nullopt) {
    EXPECT_TRUE(engine->stopped());
    ++endedCount;
    memory += kStep;
    engine = ScriptEngine::Create({.limits = {.memoryBytes = memory}});
    ASSERT_THAT(engine, NotNull());
  }
  EXPECT_THAT(endedCount, Gt(3));
}

INSTANTIATE_TEST_SUITE_P(
    Scripts, ScriptMemoryLimitAnywhereTest,
    testing::Values(
        "{let a = 1; {let b = 2; {let c = a + b; {let d = c; {let e = d; {let f = e;}}}}}}"
        "try { throw 1; } catch (e) { try { throw 2; } catch {} finally { e = 3; } }",
        "class A { #x = 1; static s = 2; get g() { return this.#x; } set g(v) { this.#x = v; } "
        "static { this.t = 1; } m() { return super.toString(); } }"
        "class B extends A { constructor() { super(); this.z = 1; } } new B().m();",
        "function f(a, b = 1, {c, d: [e]} = {d: [1]}, ...r) { return () => a + b + c + e + "
        "r.length "
        "+ arguments.length; } f(1)();"
        "async function g() { for await (const x of [1, Promise.resolve(2)]) await x; } "
        "Promise.allSettled([g(), g()]);",
        "function* h() { try { yield 1; yield* [2, 3]; } finally {} } const [p, ...q] = h();"
        "const o = {...{a: 1}, [p]: q, get x() { return 1; }}; for (const k in o) {}"
        "label: for (let i = 0; i < 3; ++i) { switch (i) { case 0: continue label; case 1: { "
        "const u = () => i; u(); break; } default: break label; } }",
        "/(?<y>a+)(?:b|c)*?(?=d)\\k<y>/dgiu.exec('AAbda'); 'aXbX'.replace(/x/gi, m => m + m);"
        "JSON.parse('{\"a\": [1, {\"b\": null}]}', (k, v) => v); JSON.stringify({a: [1]}, null, "
        "2);",
        "const map = new Map([[1, {}], [{}, 2]]); const weak = new WeakMap(); weak.set(map, map);"
        "[3, 1, 2].sort((a, b) => a - b).map(String).concat([1, [2, [3]]].flat(9)).join();"
        "(123456789n ** 20n).toString(); `a${1}`.normalize('NFD').padStart(99, 'yz');"
        "[1, 2, 3].values().map(x => x * 2).filter(x => x > 2).take(5).toArray(); eval('var "
        "z;');"));

/// Number of parts of \ref ScriptNestedBlocksMemoryTest. Each has other memory limits, so that they
/// can run at the same time.
constexpr std::size_t kNestedBlocksParts = 8;

/// The parameter is the index of the part.
class ScriptNestedBlocksMemoryTest : public testing::TestWithParam<std::size_t> {};

TEST_P(ScriptNestedBlocksMemoryTest, TheLimitCanBeReachedAnywhere) {
  // The parser needs one more scope for each block, in an array that grows.
  std::string code = "function f() {";
  for (int i = 0; i < 100'000; ++i) {
    code += "if (0) a;";
  }
  code += "}";
  constexpr std::size_t kStep = 512 * 1024;
  for (std::size_t memory = 2 * 1024 * 1024 + GetParam() * kStep; memory < 24 * 1024 * 1024;
       memory += kNestedBlocksParts * kStep) {
    const auto engine =
        ScriptEngine::Create({.limits = {.memoryBytes = memory, .runTime = std::chrono::hours(1)}});
    ASSERT_THAT(engine, NotNull());
    EXPECT_THAT(engine->run({.code = code}),
                AnyOf(Eq(std::nullopt), IsError(ScriptErrorType::MemoryLimit)))
        << "with " << memory << " bytes";
  }
}

INSTANTIATE_TEST_SUITE_P(Parts, ScriptNestedBlocksMemoryTest,
                         testing::Range<std::size_t>(0, kNestedBlocksParts));

TEST(ScriptEngine, TooLittleMemoryToStartIsNotACrash) {
  bool started = false;
  for (std::size_t memory = 0; memory <= 1024 * 1024; memory += 4099) {
    const auto engine = ScriptEngine::Create({.limits = {.memoryBytes = memory}});
    ASSERT_FALSE(started && engine == nullptr) << "Started with less memory than " << memory;
    started = engine != nullptr;
  }
  EXPECT_TRUE(started);
}

TEST_F(ScriptEngineTest, EndlessRecursionIsAnExceptionThatTheScriptCanHandle) {
  EXPECT_THAT(engine->run({.code = "const f = () => f() + 1; f();"}),
              IsException(HasSubstr("RangeError")));
  EXPECT_THAT(engine->run({.code = "const g = () => g() + 1; try { g(); } catch {}"}),
              Eq(std::nullopt));
  EXPECT_FALSE(engine->stopped());
}

TEST_F(ScriptEngineTest, OrdinaryRecursionFitsOnTheStack) {
  EXPECT_THAT(engine->run({.code = "const f = (n) => n === 0 ? 0 : 1 + f(n - 1);"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "f(100)"), Eq("100"));
}

TEST_F(ScriptEngineTest, StringThatIsTooLongIsAnException) {
  // The parts of the string are shared, so it reaches the longest length with little memory.
  EXPECT_THAT(engine->run({.code = "let text = 'a'; for (;;) text += text;"}),
              IsException(HasSubstr("string too long")));
  EXPECT_FALSE(engine->stopped());
}

TEST_F(ScriptEngineTest, DeeplyNestedSourceIsAnException) {
  const std::string nested = std::string(200'000, '(') + "1" + std::string(200'000, ')');
  EXPECT_THAT(engine->run({.code = nested}), IsError(ScriptErrorType::Exception));
  EXPECT_THAT(engine->run({.code = "new RegExp('('.repeat(100000) + ')'.repeat(100000))"}),
              IsError(ScriptErrorType::Exception));
}

TEST(ScriptEngine, LongSourceDoesNotRun) {
  const auto engine = ScriptEngine::Create({.limits = {.sourceBytes = 10}});
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(engine->run({.code = "var a = 100"}), IsError(ScriptErrorType::SourceTooLong));
  EXPECT_FALSE(engine->stopped());
  EXPECT_THAT(engine->run({.code = "var a = 10"}), Eq(std::nullopt));
}

TEST_F(ScriptEngineTest, TimeAndRandomNumbersAreFixedByDefault) {
  constexpr std::string_view kExpression =
      "[Date.now(), new Date().getTimezoneOffset(), Math.random(), Math.random()]";
  const std::string first = Evaluate(*engine, kExpression);
  EXPECT_THAT(first, testing::StartsWith("0,0,"));

  const auto same = ScriptEngine::Create();
  EXPECT_THAT(Evaluate(*same, kExpression), Eq(first));

  const auto other = ScriptEngine::Create({.randomSeed = 1});
  EXPECT_THAT(Evaluate(*other, kExpression), testing::Ne(first));
}

TEST(ScriptEngine, UsesTheClockOfTheApplication) {
  std::int64_t seconds = 5;
  const auto engine = ScriptEngine::Create({
      .clock = [&] { return seconds * 1'000'000'000; },
      .timezoneOffsetMinutes = -120,
  });
  ASSERT_THAT(engine, NotNull());
  EXPECT_THAT(Evaluate(*engine, "Date.now()"), Eq("5000"));
  seconds = 6;
  EXPECT_THAT(Evaluate(*engine, "Date.now()"), Eq("6000"));
  EXPECT_THAT(Evaluate(*engine, "new Date().getTimezoneOffset()"), Eq("-120"));
}

TEST_F(ScriptEngineTest, ModulesCannotBeImported) {
  EXPECT_THAT(engine->run({.code = "import('fs');"}), IsError(ScriptErrorType::Exception));
}

TEST_F(ScriptEngineTest, CanMoveToAnotherThread) {
  EXPECT_THAT(engine->run({.code = "var value = 1;"}), Eq(std::nullopt));
  std::string result;
  std::thread([&] { result = Evaluate(*engine, "value + 1"); }).join();
  EXPECT_THAT(result, Eq("2"));
}

TEST_F(ScriptEngineTest, EnginesDoNotShareGlobals) {
  const auto other = ScriptEngine::Create();
  EXPECT_THAT(engine->run({.code = "var shared = 1;"}), Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*other, "typeof shared"), Eq("undefined"));
}

/// Everything that a script can reach by name. Review each new name: it is available to files that
/// nobody has checked.
TEST_F(ScriptEngineTest, OnlyTheseGlobalsExist) {
  EXPECT_THAT(Evaluate(*engine, "Object.getOwnPropertyNames(globalThis).sort().join(' ')"),
              Eq("AggregateError Array AsyncDisposableStack BigInt Boolean Date DisposableStack "
                 "Error EvalError Function Infinity "
                 "InternalError Iterator JSON Map Math NaN Number Object Promise RangeError "
                 "ReferenceError Reflect RegExp Set String SuppressedError Symbol SyntaxError "
                 "TypeError URIError WeakMap WeakSet decodeURI decodeURIComponent encodeURI "
                 "encodeURIComponent escape eval globalThis isFinite isNaN parseFloat parseInt "
                 "queueMicrotask undefined unescape"));
}

/// Scripts can call the global function `host`, which calls \ref host.
class ScriptNestedCallTest : public ScriptEngineTest {
protected:
  void SetUp() override {
    ScriptEngineTest::SetUp();
    ASSERT_THAT(engine->call([this](JSContext* context) { return addHost(context); }),
                Eq(std::nullopt));
  }

  bool addHost(JSContext* context) {
    JS_SetContextOpaque(context, this);
    const JSValue global = JS_GetGlobalObject(context);
    const int result =
        JS_SetPropertyStr(context, global, "host", JS_NewCFunction(context, &CallHost, "host", 0));
    JS_FreeValue(context, global);
    return result >= 0;
  }

  static JSValue CallHost(JSContext* context, JSValueConst, int, JSValueConst*) {
    static_cast<ScriptNestedCallTest*>(JS_GetContextOpaque(context))->host();
    return JS_UNDEFINED;
  }

  std::function<void()> host;
};

TEST_F(ScriptNestedCallTest, InnerScriptRunsAtOnce) {
  host = [this] { EXPECT_THAT(engine->run({.code = "log.push('inner')"}), Eq(std::nullopt)); };
  EXPECT_THAT(engine->run({.code = "var log = ['before']; host(); log.push('after')"}),
              Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "log"), Eq("before,inner,after"));
}

TEST_F(ScriptNestedCallTest, ExceptionOfTheInnerCallDoesNotReachTheOuterScript) {
  host = [this] { EXPECT_THAT(engine->run({.code = "throw 1"}), IsException(Eq("1"))); };
  EXPECT_THAT(engine->run({.code = "host(); throw 2"}), IsException(Eq("2")));
}

TEST_F(ScriptNestedCallTest, PromiseCallbacksRunAfterTheOutermostCall) {
  host = [this] {
    EXPECT_THAT(engine->run({.code = "queueMicrotask(() => log.push('callback'))"}),
                Eq(std::nullopt));
  };
  EXPECT_THAT(engine->run({.code = "var log = []; host(); log.push('after')"}), Eq(std::nullopt));
  EXPECT_THAT(Evaluate(*engine, "log"), Eq("after,callback"));
}

TEST_F(ScriptNestedCallTest, LimitOfTheInnerCallEndsTheEngineAfterTheOutermostCall) {
  host = [this] {
    EXPECT_THAT(engine->run({.code = "for (;;);"}), IsError(ScriptErrorType::Stopped));
    EXPECT_TRUE(engine->stopped());
    EXPECT_THAT(engine->memoryUsed(), testing::Gt(0u));

    bool isCalled = false;
    EXPECT_THAT(engine->call([&](JSContext*) { return isCalled = true; }),
                IsError(ScriptErrorType::Stopped));
    EXPECT_FALSE(isCalled);
  };
  EXPECT_THAT(engine->run({.code = "host()"}), IsError(ScriptErrorType::TimeLimit));
  EXPECT_THAT(engine->memoryUsed(), Eq(0u));
}

TEST_F(ScriptNestedCallTest, InnerCallsShareTheTimeOfTheOutermostCall) {
  host = [this] { std::ignore = engine->run({.code = ""}); };
  EXPECT_THAT(engine->run({.code = "for (let i = 0; i < 100; ++i) host()"}), Eq(std::nullopt));
  EXPECT_THAT(engine->run({.code = "for (let i = 0; i < 1100; ++i) host()"}),
              IsError(ScriptErrorType::TimeLimit));
}

/// @test The time limit can end the parser at each token. The host then always gets the error of
/// the limit, and a script cannot call a function any more. The code is correct, so nothing else
/// can lead to the catch block.
TEST_F(ScriptNestedCallTest, NothingRunsAfterTheTimeLimitInTheParser) {
  int hostCalls = 0;
  host = [&] { ++hostCalls; };
  for (const std::string_view body : {kCodeWithBrackets, std::string_view("(y)/z/2")}) {
    const std::string code = "try { eval('() => {" + std::string(body) + "}'); } catch { host(); }";
    for (int loops = 0; loops < 1000; ++loops) {
      const auto limited =
          ScriptEngine::Create({.limits = {.runTime = std::chrono::hours(1), .timeChecks = 0}});
      ASSERT_THAT(limited, NotNull());
      const std::optional<ScriptError> error = limited->call([&](JSContext* context) {
        return addHost(context) && EvaluateCode(context, Loops(loops / 5, loops % 5)) &&
               EvaluateCode(context, code);
      });
      ASSERT_THAT(error, IsError(ScriptErrorType::TimeLimit));
    }
  }
  EXPECT_THAT(hostCalls, Eq(0));
}

TEST_F(ScriptNestedCallTest, WorkOfAFunctionCountsIfItChecksTheLimits) {
  host = [this] {
    EXPECT_TRUE(engine->checkLimits());
    while (engine->checkLimits()) {}
  };
  EXPECT_THAT(engine->run({.code = "host()"}), IsError(ScriptErrorType::TimeLimit));
}

TEST_F(ScriptNestedCallTest, EndlessRecursionThroughAFunctionReachesTheStackLimit) {
  std::optional<ScriptError> innermost;
  host = [&] {
    if (std::optional<ScriptError> error = engine->run({.code = "host()"})) {
      innermost = std::move(error);
    }
  };
  EXPECT_THAT(engine->run({.code = "host()"}), Eq(std::nullopt));
  EXPECT_THAT(innermost, IsException(HasSubstr("stack")));
  EXPECT_FALSE(engine->stopped());
}

/// Runs a function of the application once in a new engine.
std::optional<ScriptError> CallOnce(ScriptEngine& engine, const std::function<void()>& function) {
  return engine.call([&function](JSContext*) {
    function();
    return true;
  });
}

TEST(ScriptEngineLimit, WrittenTextCountsForOneOutermostCall) {
  ScriptOptions options = FixedTimeOptions();
  options.limits.writtenBytes = 10;
  const auto engine = ScriptEngine::Create(std::move(options));
  EXPECT_THAT(CallOnce(*engine,
                       [&] {
                         EXPECT_TRUE(engine->countWritten(6));
                         EXPECT_TRUE(engine->countWritten(4));
                       }),
              Eq(std::nullopt));
  EXPECT_THAT(CallOnce(*engine,
                       [&] {
                         EXPECT_TRUE(engine->countWritten(6));
                         EXPECT_FALSE(engine->countWritten(5));
                       }),
              IsError(ScriptErrorType::WriteLimit));
  EXPECT_TRUE(engine->stopped());
}

/// The sum of two lengths must not wrap around.
TEST(ScriptEngineLimit, LongestPossibleTextReachesTheLimit) {
  const auto engine = ScriptEngine::Create(FixedTimeOptions());
  EXPECT_THAT(
      CallOnce(*engine,
               [&] {
                 EXPECT_TRUE(engine->countWritten(1));
                 EXPECT_FALSE(engine->countWritten(std::numeric_limits<std::size_t>::max()));
               }),
      IsError(ScriptErrorType::WriteLimit));
}

TEST(ScriptEngineLimit, FunctionOfTheApplicationCanReachALimit) {
  int ends = 0;
  ScriptOptions options = FixedTimeOptions();
  options.onEnd = [&ends] { ++ends; };
  const auto engine = ScriptEngine::Create(std::move(options));
  EXPECT_THAT(CallOnce(*engine,
                       [&] {
                         engine->reachLimit(ScriptErrorType::NodeLimit);
                         EXPECT_FALSE(engine->checkLimits());
                         EXPECT_THAT(ends, Eq(0));
                       }),
              IsError(ScriptErrorType::NodeLimit));
  EXPECT_THAT(ends, Eq(1));
  EXPECT_THAT(engine->memoryUsed(), Eq(0u));
}

TEST_F(ScriptEngineTest, ThreadsTakeTurns) {
  constexpr int kRuns = 200;
  ASSERT_THAT(engine->run({.code = "var count = 0"}), Eq(std::nullopt));
  const auto work = [this] {
    for (int i = 0; i < kRuns; ++i) {
      EXPECT_THAT(engine->run({.code = "((n) => { count += n })(1)"}), Eq(std::nullopt));
    }
  };
  std::thread first(work);
  std::thread second(work);
  first.join();
  second.join();
  EXPECT_THAT(Evaluate(*engine, "count"), Eq("400"));
}

}  // namespace
}  // namespace donner::script
