#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::DoubleEq;
using testing::ElementsAre;
using testing::Eq;
using testing::HasSubstr;
using testing::Optional;

namespace donner::script {
namespace {

class ScriptTimersTest : public DomBindingsTest {
protected:
  void SetUp() override { load(); }

  /// Load a document. Scripts can use `log` to record values for \ref log.
  void load(ScriptOptions options = TestOptions()) {
    document = Parse(R"(<g id="group"/>)");
    bindings = DomBindings::Create(*document, std::move(options), [this](const ScriptError& error) {
      errors.push_back(error.message);
    });
    ASSERT_THAT(bindings, testing::NotNull());
    ASSERT_THAT(run("let entries = []; const log = (...values) => entries.push(values.join(' '));"),
                Eq(std::nullopt));
  }

  /// Set the time in milliseconds, and get what the scripts recorded meanwhile.
  std::string logAt(double time) {
    EXPECT_THAT(bindings->setTime(std::chrono::duration<double, std::milli>(time)),
                Eq(std::nullopt));
    return evaluate("(e => (entries = [], e.join()))(entries)");
  }

  std::vector<std::string> errors;
};

TEST_F(ScriptTimersTest, TimersRunInTheOrderOfTheirTimes) {
  EXPECT_THAT(run("setTimeout(log, 20, 'c'); setTimeout(log, 10, 'a', 1); setTimeout(log, 10, 'b');"
                  "setTimeout(log, 21, 'd')"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(9), Eq(""));
  EXPECT_THAT(logAt(20), Eq("a 1,b,c"));
  EXPECT_THAT(logAt(30), Eq("d"));
  EXPECT_THAT(logAt(40), Eq(""));
}

TEST_F(ScriptTimersTest, DelayIsAWholeNumberThatIsNotNegative) {
  EXPECT_THAT(run("setTimeout(log, -5, 'negative'); setTimeout(log, NaN, 'nan');"
                  "setTimeout(() => log('missing')); setTimeout(log, '7.9', 'text');"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(0), Eq("negative,nan,missing"));
  EXPECT_THAT(logAt(7), Eq("text"));
}

TEST_F(ScriptTimersTest, IntervalKeepsItsDistance) {
  EXPECT_THAT(run("setInterval(() => log(performance.now()), 10)"), Eq(std::nullopt));
  EXPECT_THAT(logAt(12), Eq("12"));
  EXPECT_THAT(logAt(19), Eq(""));
  EXPECT_THAT(logAt(20), Eq("20"));
}

/// The sums of these steps are not exact, neither here nor in the application.
TEST_F(ScriptTimersTest, IntervalRunsAtEachOfItsTimes) {
  EXPECT_THAT(run("var count = 0; setInterval(() => ++count, 10)"), Eq(std::nullopt));
  std::chrono::duration<double> time(0);
  for (int i = 1; i <= 1000; ++i) {
    time += std::chrono::duration<double>(0.01);
    EXPECT_THAT(bindings->setTime(time), Eq(std::nullopt));
    ASSERT_THAT(evaluate("count"), Eq(std::to_string(i)));
  }
}

TEST_F(ScriptTimersTest, OnlyTimersGetTheGlobalObjectAsThis) {
  EXPECT_THAT(
      run("function strict(name) { 'use strict'; log(name, this === globalThis); }"
          "setTimeout(strict, 1, 'timeout'); setInterval(strict, 1, 'interval');"
          "requestAnimationFrame(function() { 'use strict'; log('frame', this === undefined); })"),
      Eq(std::nullopt));
  EXPECT_THAT(logAt(1), Eq("timeout true,interval true,frame true"));
}

TEST_F(ScriptTimersTest, NextTimeIsThatOfTheFirstTimer) {
  using Milliseconds = std::chrono::duration<double, std::milli>;
  const auto nextTime = [this]() {
    const auto time = bindings->nextTime();
    return time ? std::make_optional(Milliseconds(*time).count()) : std::nullopt;
  };
  EXPECT_THAT(nextTime(), Eq(std::nullopt));
  EXPECT_THAT(run("setTimeout(log, 50); const frequent = setInterval(log, 20)"), Eq(std::nullopt));
  EXPECT_THAT(nextTime(), Optional(DoubleEq(20)));
  logAt(30);
  EXPECT_THAT(nextTime(), Optional(DoubleEq(40)));
  EXPECT_THAT(run("clearInterval(frequent)"), Eq(std::nullopt));
  EXPECT_THAT(nextTime(), Optional(DoubleEq(50)));
  EXPECT_THAT(run("requestAnimationFrame(log)"), Eq(std::nullopt));
  EXPECT_THAT(nextTime(), Optional(DoubleEq(30))) << "An animation frame runs as soon as possible";
  logAt(50);
  EXPECT_THAT(nextTime(), Eq(std::nullopt));
}

/// An application must not get a time just after the current one, or it would draw a frame for it.
TEST_F(ScriptTimersTest, NextTimeIsExactIfAFunctionDoesNotWait) {
  for (const double frame : {1.0, 250.0, 484.0}) {
    SCOPED_TRACE(frame);
    const std::chrono::duration<double> time(frame / 60.0);
    EXPECT_THAT(bindings->setTime(time), Eq(std::nullopt));
    EXPECT_THAT(run("requestAnimationFrame(log)"), Eq(std::nullopt));
    EXPECT_THAT(bindings->nextTime(), Eq(time));
    EXPECT_THAT(bindings->setTime(time), Eq(std::nullopt));
    EXPECT_THAT(run("setTimeout(log, 0)"), Eq(std::nullopt));
    EXPECT_THAT(bindings->nextTime(), Eq(time));
  }
}

TEST_F(ScriptTimersTest, IntervalRunsOnceAfterAJump) {
  EXPECT_THAT(run("setInterval(() => log(performance.now()), 10)"), Eq(std::nullopt));
  EXPECT_THAT(logAt(1000), Eq("1000"));
  EXPECT_THAT(logAt(1009), Eq(""));
  EXPECT_THAT(logAt(1010), Eq("1010"));
}

TEST_F(ScriptTimersTest, IntervalCanRemoveItself) {
  EXPECT_THAT(run("const id = setInterval(() => { log('run'); clearInterval(id) }, 10)"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(10), Eq("run"));
  EXPECT_THAT(logAt(20), Eq(""));
}

TEST_F(ScriptTimersTest, NewTimersWaitForTheNextTime) {
  EXPECT_THAT(run("const again = () => { log(performance.now()); setTimeout(again, 0); };"
                  "const frame = (t) => { log('f' + t); requestAnimationFrame(frame); };"
                  "again(); frame(0)"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(0), Eq("0,f0,0,f0"));
  EXPECT_THAT(logAt(5), Eq("5,f5"));
}

TEST_F(ScriptTimersTest, RemovedFunctionsDoNotRun) {
  EXPECT_THAT(run("const a = setTimeout(log, 10, 'a');"
                  "const b = setTimeout(() => clearTimeout(c), 10);"
                  "const c = setTimeout(log, 10, 'c');"
                  "const d = requestAnimationFrame(() => log('d'));"
                  "const e = requestAnimationFrame(() => log('e'));"
                  "clearTimeout(a); cancelAnimationFrame(d); clearTimeout(e); clearTimeout(99);"
                  "clearTimeout()"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(10), Eq("e"));
}

TEST_F(ScriptTimersTest, AnimationFramesRunAfterTimers) {
  EXPECT_THAT(run("requestAnimationFrame(t => log('frame', t)); setTimeout(log, 10, 'timer')"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(16), Eq("timer,frame 16"));
}

TEST_F(ScriptTimersTest, MovingTheTimeBackRunsOnlyFrames) {
  EXPECT_THAT(logAt(100), Eq(""));
  EXPECT_THAT(run("setTimeout(log, 10, 'timer'); requestAnimationFrame(t => log('frame', t))"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(50), Eq("frame 50"));
  EXPECT_THAT(logAt(110), Eq("timer"));
}

TEST_F(ScriptTimersTest, TextIsAScript) {
  EXPECT_THAT(run("setTimeout(\"log('text')\", 10); setTimeout('log(', 10)"), Eq(std::nullopt));
  EXPECT_THAT(logAt(10), Eq("text"));
  EXPECT_THAT(errors, ElementsAre(HasSubstr("SyntaxError")));
}

TEST_F(ScriptTimersTest, ExceptionEndsOnlyOneFunction) {
  EXPECT_THAT(run("setTimeout(() => { throw new Error('first') }, 1); setTimeout(log, 2, 'second');"
                  "requestAnimationFrame(() => { throw new Error('third') });"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(10), Eq("second"));
  EXPECT_THAT(errors, ElementsAre(HasSubstr("first"), HasSubstr("third")));
}

TEST_F(ScriptTimersTest, RejectedPromiseGoesToTheErrorHandler) {
  run("setTimeout(async () => { throw new Error('late'); }, 0)");
  EXPECT_THAT(bindings->setTime(std::chrono::seconds(1)), Eq(std::nullopt));
  EXPECT_THAT(errors, testing::ElementsAre(HasSubstr("late")));
}

TEST_F(ScriptTimersTest, PromisesOfAFunctionRunBeforeTheNextFunction) {
  EXPECT_THAT(run("const later = f => Promise.resolve().then(f); let removed;"
                  "setTimeout(() => later(() => clearTimeout(removed)), 0);"
                  "removed = setTimeout(log, 0, 'removed');"
                  "setTimeout(() => { later(() => log('promise')); log('timer'); }, 0);"
                  "requestAnimationFrame(() => { later(() => log('promise 2')); log('frame'); });"
                  "requestAnimationFrame(() => log('frame 2'));"),
              Eq(std::nullopt));
  EXPECT_THAT(logAt(0), Eq("timer,promise,frame,promise 2,frame 2"));
}

TEST_F(ScriptTimersTest, ErrorsAreReportedInTheirOrder) {
  run("setTimeout(async () => { throw new Error('first'); }, 0);"
      "setTimeout(() => { throw new Error('second'); }, 0);"
      "setTimeout(async () => { throw new Error('third'); }, 0);");
  EXPECT_THAT(logAt(0), Eq(""));
  EXPECT_THAT(errors, ElementsAre(HasSubstr("first"), HasSubstr("second"), HasSubstr("third")));
}

TEST_F(ScriptTimersTest, PromisesWaitForTheScriptThatSetsTheTime) {
  document->svgElement().addEventListener("tick", [this](svg::DomEvent&) {
    EXPECT_THAT(bindings->setTime(std::chrono::seconds(1)), Eq(std::nullopt));
  });
  EXPECT_THAT(run("setTimeout(log, 0, 'timer'); Promise.resolve().then(() => log('promise'));"
                  "document.documentElement.dispatchEvent(new Event('tick')); log('end');"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("entries.join()"), Eq("timer,end,promise"));
}

TEST_F(ScriptTimersTest, TimesThatAreNotFiniteAreIgnored) {
  using Seconds = std::chrono::duration<double>;
  run("var count = 0; setInterval(() => ++count, 1000)");
  EXPECT_THAT(bindings->setTime(Seconds(1)), Eq(std::nullopt));
  for (const double time :
       {std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN()}) {
    EXPECT_THAT(bindings->setTime(Seconds(time)), Eq(std::nullopt));
    EXPECT_THAT(evaluate("[performance.now(), Date.now(), count].join()"), Eq("1000,1000,1"));
  }
  EXPECT_THAT(bindings->setTime(Seconds(1e300)), Eq(std::nullopt));
  EXPECT_THAT(evaluate("[Date.now(), count].join()"), Eq("9000000000000,2"));
}

TEST_F(ScriptTimersTest, AnimationFrameNeedsAFunction) {
  EXPECT_THAT(run("requestAnimationFrame('log()')"), IsError(ScriptErrorType::Exception));
}

TEST_F(ScriptTimersTest, DateFollowsTheTimeOfTheDocument) {
  EXPECT_THAT(logAt(1500), Eq(""));
  EXPECT_THAT(evaluate("Date.now()"), Eq("1500"));
}

TEST_F(ScriptTimersTest, ApplicationCanSetTheClock) {
  ScriptOptions options = TestOptions();
  options.clock = [] { return 42'000'000; };
  load(std::move(options));
  EXPECT_THAT(logAt(1500), Eq(""));
  EXPECT_THAT(evaluate("[Date.now(), performance.now()]"), Eq("42,1500"));
}

TEST_F(ScriptTimersTest, TimerLimit) {
  ScriptOptions options = TestOptions();
  options.limits.timers = 10;
  load(std::move(options));
  EXPECT_THAT(
      run("for (let i = 0; i < 100; ++i) clearTimeout(setTimeout(log, 1));"
          "for (let i = 0; i < 5; ++i) { setTimeout(log, 1, i); requestAnimationFrame(log) }"),
      Eq(std::nullopt));
  EXPECT_THAT(run("setTimeout(log, 1)"), IsError(ScriptErrorType::TimerLimit));
}

/// All functions together have the time of one call.
TEST_F(ScriptTimersTest, TimeLimitEndsAllTimers) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 10'000;
  load(std::move(options));
  EXPECT_THAT(run("for (let i = 0; i < 100; ++i) setInterval(() => { for (;;); }, 1)"),
              Eq(std::nullopt));
  EXPECT_THAT(bindings->setTime(std::chrono::seconds(1)), IsError(ScriptErrorType::TimeLimit));
  EXPECT_THAT(bindings->engine().stopped(), Eq(true));
}

TEST_F(ScriptTimersTest, NothingRunsAfterTheDocumentWasDeleted) {
  EXPECT_THAT(run("setTimeout(() => { throw 1 }, 1)"), Eq(std::nullopt));
  document.reset();
  EXPECT_THAT(bindings->setTime(std::chrono::seconds(1)), Eq(std::nullopt));
  EXPECT_THAT(errors, testing::IsEmpty());
}

}  // namespace
}  // namespace donner::script
