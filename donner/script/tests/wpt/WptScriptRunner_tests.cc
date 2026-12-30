#include "donner/script/tests/wpt/WptScriptRunner.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>

#include "donner/base/tests/Runfiles.h"
#include "donner/script/tests/wpt/WptExpectations.h"

namespace donner::script {
namespace {

using testing::_;
using testing::ElementsAre;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::SizeIs;

auto IsSubtest(std::string_view name, WptStatus status, const auto& message) {
  return testing::AllOf(testing::Field("name", &WptSubtest::name, name),
                        testing::Field("status", &WptSubtest::status, status),
                        testing::Field("message", &WptSubtest::message, message));
}

auto IsResult(WptFileStatus status, const auto& message, const auto& subtests) {
  return testing::AllOf(testing::Field("status", &WptResult::status, status),
                        testing::Field("message", &WptResult::message, message),
                        testing::Field("subtests", &WptResult::subtests, subtests));
}

}  // namespace

/// Prints a subtest in the failures of these tests.
void PrintTo(const WptSubtest& subtest, std::ostream* os) {
  *os << subtest.status << " " << subtest.name << ": " << subtest.message;
}

/// Prints a result in the failures of these tests.
void PrintTo(const WptResult& result, std::ostream* os) {
  *os << result.status << ": " << result.message;
  for (const WptSubtest& subtest : result.subtests) {
    *os << "\n  ";
    PrintTo(subtest, os);
  }
  for (const std::string& note : result.notes) {
    *os << "\n  note: " << note;
  }
}

namespace {

/// Runs documents from a folder that also has the real testharness.js.
class WptScriptRunnerTest : public testing::Test {
protected:
  void SetUp() override {
    const testing::TestInfo* const info = testing::UnitTest::GetInstance()->current_test_info();
    root_ = std::filesystem::path(testing::TempDir()) / "wpt_script_runner" / info->name();
    std::filesystem::remove_all(root_);
    const std::filesystem::path harness =
        Runfiles::instance().Rlocation("third_party/web-platform-tests/resources/testharness.js");
    std::filesystem::create_directories(root_ / "resources");
    std::filesystem::copy_file(harness, root_ / "resources/testharness.js");
  }

  void write(std::string_view path, std::string_view text) {
    const std::filesystem::path file = root_ / path;
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
  }

  WptResult run(std::string_view path) { return RunWptScriptTest(root_, path); }

  /// Run a document with the harness and then \p contents.
  WptResult runDocument(std::string_view contents) {
    write("svg/test.svg", std::string(R"(<svg xmlns="http://www.w3.org/2000/svg"
        xmlns:h="http://www.w3.org/1999/xhtml">
      <h:script src="/resources/testharness.js"/>
      <h:script src="/resources/testharnessreport.js"/>)") +
                              std::string(contents) + "</svg>");
    return run("svg/test.svg");
  }

  /// Run a document with one script.
  WptResult runScript(std::string_view code) {
    return runDocument("<script><![CDATA[" + std::string(code) + "]]></script>");
  }

  std::filesystem::path root_;
};

TEST_F(WptScriptRunnerTest, ReportsPassAndFailure) {
  EXPECT_THAT(
      runScript(R"(
    test(() => assert_equals(1 + 1, 2), "good");
    test(() => assert_equals(1 + 1, 3, "sum"), "bad");
    test(() => missingFunction(), "missing");
  )"),
      IsResult(
          WptFileStatus::Ok, "",
          ElementsAre(IsSubtest("good", WptStatus::Pass, ""),
                      IsSubtest("bad", WptStatus::Fail, "assert_equals: sum expected 3 but got 2"),
                      IsSubtest("missing", WptStatus::Fail, "missingFunction is not defined"))));
}

TEST_F(WptScriptRunnerTest, ReportsTestsThatDoNotEnd) {
  EXPECT_THAT(runScript(R"(
    test(() => {}, "good");
    promise_test(() => new Promise(() => {}), "waits forever");
    promise_test(async () => {}, "waits for its turn");
  )"),
              IsResult(WptFileStatus::Timeout, "",
                       ElementsAre(IsSubtest("good", WptStatus::Pass, ""),
                                   IsSubtest("waits forever", WptStatus::Timeout, _),
                                   IsSubtest("waits for its turn", WptStatus::NotRun, _))));
}

TEST_F(WptScriptRunnerTest, ReportsAnErrorOutsideOfTests) {
  EXPECT_THAT(runScript(R"(
    test(() => {}, "before");
    missingFunction();
    test(() => {}, "after");
  )"),
              IsResult(WptFileStatus::Error, HasSubstr("missingFunction is not defined"),
                       ElementsAre(IsSubtest("before", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, ReportsASyntaxError) {
  EXPECT_THAT(runScript("test(() => {}, 'never runs'"),
              IsResult(WptFileStatus::Error, HasSubstr("SyntaxError"), IsEmpty()));
}

TEST_F(WptScriptRunnerTest, ReportsAnErrorInATimer) {
  EXPECT_THAT(runScript(R"(
    async_test(() => {}, "waits");
    setTimeout(() => { throw new Error("late"); }, 20);
  )"),
              IsResult(WptFileStatus::Error, HasSubstr("late"), SizeIs(1)));
}

TEST_F(WptScriptRunnerTest, ReportsAnUnhandledRejection) {
  EXPECT_THAT(runScript(R"(
    async_test(() => {}, "waits");
    Promise.reject(new Error("nobody listens"));
  )"),
              IsResult(WptFileStatus::Error, HasSubstr("nobody listens"), SizeIs(1)));
}

TEST_F(WptScriptRunnerTest, EndsAHarnessThatWaitsForever) {
  EXPECT_THAT(runScript(R"(
    setup({explicit_timeout: true});
    test(() => {}, "good");
    async_test(() => {}, "waits");
  )"),
              IsResult(WptFileStatus::NotFinished, "The harness did not end",
                       ElementsAre(IsSubtest("good", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, EndsAnEndlessLoopAndKeepsEarlierResults) {
  write("svg/loop.js", "test(() => { while (true) {} }, 'endless');");
  EXPECT_THAT(runDocument(R"(
    <script>test(() => {}, "good");</script>
    <script href="loop.js"/>
    <script>test(() => {}, "never runs");</script>
  )"),
              IsResult(WptFileStatus::LimitReached, _,
                       ElementsAre(IsSubtest("good", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, EndsAnEndlessLoopInATimer) {
  EXPECT_THAT(runScript(R"(
    test(() => {}, "good");
    async_test(() => {}, "waits");
    setTimeout(() => { while (true) {} }, 20);
  )"),
              IsResult(WptFileStatus::LimitReached, _,
                       ElementsAre(IsSubtest("good", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, ReportsAFileThatIsNotXml) {
  write("svg/broken.svg", "<svg><g></svg>");
  EXPECT_THAT(run("svg/broken.svg"),
              IsResult(WptFileStatus::NotLoaded, testing::Not(IsEmpty()), IsEmpty()));
  EXPECT_THAT(run("svg/missing.svg"),
              IsResult(WptFileStatus::NotLoaded, "Cannot read the file", IsEmpty()));
}

TEST_F(WptScriptRunnerTest, ReportsAFileWithoutTheHarness) {
  write("svg/empty.svg",
        R"(<svg xmlns="http://www.w3.org/2000/svg"><script>test(() => {}, "a");</script></svg>)");
  EXPECT_THAT(run("svg/empty.svg"),
              IsResult(WptFileStatus::NotFinished, HasSubstr("test is not defined"), IsEmpty()));
}

TEST_F(WptScriptRunnerTest, RunsAllKindsOfScriptsInDocumentOrder) {
  write("svg/a.js", "order.push('relative');");
  write("shared/b.js", "order.push('root');");
  write("svg/c.js", "order.push('xlink');");
  const WptResult result = runDocument(R"(
    <script>var order = [];</script>
    <g><h:script src="a.js"/></g>
    <script href="/shared/b.js"/>
    <script xmlns:xlink="http://www.w3.org/1999/xlink" xlink:href="c.js"/>
    <script href="missing.js"/>
    <script type="module">order.push('module');</script>
    <script>order.push('a &lt; b');<![CDATA[order.push('c < d');]]></script>
    <other:script xmlns:other="urn:other">order.push('other');</other:script>
    <script>test(() => assert_equals(order.join(), 'relative,root,xlink,a &lt; b,c &lt; d'), "order");
    </script>)");
  EXPECT_THAT(result, IsResult(WptFileStatus::Ok, "",
                               ElementsAre(IsSubtest("order", WptStatus::Pass, ""))));
  EXPECT_THAT(result.notes, ElementsAre("Did not find missing.js", "Did not run a module"));
}

TEST_F(WptScriptRunnerTest, KeepsAnyNameAndMessage) {
  EXPECT_THAT(runScript(R"(
    test(() => {}, 'quote " percent %41 line\nbreak \\n é 😀');
    test(() => { throw new Error("100% é\nnext"); }, "error");
    test(() => {}, "\ud800");
  )"),
              IsResult(WptFileStatus::Ok, "",
                       ElementsAre(IsSubtest("quote \" percent %41 line\nbreak \\n é 😀",
                                             WptStatus::Pass, ""),
                                   IsSubtest("error", WptStatus::Fail, "100% é\nnext"),
                                   IsSubtest("U+d800", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, ReadsMoreResultsThanOneMessageHolds) {
  const WptResult result = runScript(R"(
    for (let i = 0; i < 500; ++i) { test(() => {}, `number ${i}`); }
  )");
  ASSERT_THAT(result.subtests, SizeIs(500));
  EXPECT_THAT(result.subtests.back(), IsSubtest("number 499", WptStatus::Pass, ""));
}

TEST_F(WptScriptRunnerTest, TimeGoesForwardInFrames) {
  EXPECT_THAT(runScript(R"(
    async_test((t) => {
      const times = [];
      const note = () => times.push(Math.round(performance.now()));
      requestAnimationFrame(note);
      setTimeout(note, 20);
      setTimeout(t.step_func_done(() => assert_equals(times.join(), "17,33")), 1000);
    }, "time");
  )"),
              IsResult(WptFileStatus::Ok, "", ElementsAre(IsSubtest("time", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, WindowListenersCanBeRemoved) {
  EXPECT_THAT(runScript(R"(
    promise_test(async (t) => {
      let calls = 0;
      const count = () => { ++calls; };
      addEventListener("load", count);
      removeEventListener("error", count);
      addEventListener("load", assert_unreached);
      removeEventListener("load", assert_unreached);
      // The harness removes the listeners of a watcher when the test ends.
      await new EventWatcher(t, window, "load").wait_for("load");
      assert_equals(calls, 1);
    }, "load");
  )"),
              IsResult(WptFileStatus::Ok, "", ElementsAre(IsSubtest("load", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, CallsTheEventHandlersOfTheWindow) {
  EXPECT_THAT(runScript(R"(
    const order = [];
    addEventListener("load", () => order.push("listener"));
    async_test((t) => {
      onload = t.step_func_done((event) => {
        assert_equals(event.type, "load");
        assert_array_equals(order, ["listener"]);
      });
    }, "load");
  )"),
              IsResult(WptFileStatus::Ok, "", ElementsAre(IsSubtest("load", WptStatus::Pass, ""))));
}

TEST_F(WptScriptRunnerTest, ReportsAnErrorInAnEventHandlerOfTheWindow) {
  EXPECT_THAT(runScript(R"(
    async_test(() => {}, "never");
    window.onload = () => { throw new Error("broken"); };
  )"),
              IsResult(WptFileStatus::Error, HasSubstr("broken"),
                       ElementsAre(IsSubtest("never", WptStatus::Timeout, _))));
}

TEST_F(WptScriptRunnerTest, ReadsNoFilesOutsideOfTheRoot) {
  // Both files exist, so only the check of the path can refuse them.
  const std::filesystem::path outside = root_.parent_path() / "outside.js";
  std::ofstream(outside, std::ios::binary) << "test(() => {}, 'outside');";
  write("inside.js", "test(() => {}, 'inside');");
  const std::string absolute = "/" + outside.generic_string();
  const WptResult result = runDocument(R"(<script href="../inside.js"/>
      <script href="../../outside.js"/>
      <script href="/../outside.js"/>
      <script href=")" + absolute + R"("/>)");
  EXPECT_THAT(result, IsResult(WptFileStatus::Ok, "",
                               ElementsAre(IsSubtest("inside", WptStatus::Pass, ""))));
  EXPECT_THAT(result.notes, ElementsAre("Did not find ../../outside.js",
                                        "Did not find /../outside.js", "Did not find " + absolute));
}

TEST_F(WptScriptRunnerTest, PreludeAddsOnlyWhatTheHarnessNeeds) {
  write("svg/names.svg", R"(<svg xmlns="http://www.w3.org/2000/svg"
      xmlns:h="http://www.w3.org/1999/xhtml">
    <script>
      {
        const names = Object.keys(globalThis);
        wptRunner.added = names.slice(names.indexOf("wptRunner")).join();
      }
    </script>
    <h:script src="/resources/testharness.js"/>
    <h:script src="/resources/testharnessreport.js"/>
    <script>
      const added =
          "wptRunner,window,self,parent,location,addEventListener,removeEventListener";
      test(() => assert_equals(wptRunner.added, added), "added");
      test(() => assert_equals(location.pathname, "/svg/names.svg"), "location");
    </script></svg>)");
  EXPECT_THAT(run("svg/names.svg"),
              IsResult(WptFileStatus::Ok, "",
                       ElementsAre(IsSubtest("added", WptStatus::Pass, ""),
                                   IsSubtest("location", WptStatus::Pass, ""))));
}

TEST(WptExpectations, TextKeepsAllResults) {
  const WptResult result{.status = WptFileStatus::Error,
                         .message = "not part of the text",
                         .subtests = {{"b: c", WptStatus::Pass, ""},
                                      {"two\nlines \\n", WptStatus::Fail, "why"},
                                      {"", WptStatus::NotRun, ""}},
                         .notes = {}};
  const WptExpectations expectations = {{"svg/a.svg", ExpectationOf(result)},
                                        {"svg/b.svg", {"TIMEOUT"}}};
  EXPECT_THAT(FormatExpectations(expectations), testing::EndsWith("\n"
                                                                  "svg/a.svg: ERROR\n"
                                                                  "  PASS b: c\n"
                                                                  "  FAIL two\\nlines \\\\n\n"
                                                                  "  NOTRUN \n"
                                                                  "\n"
                                                                  "svg/b.svg: TIMEOUT\n"));
  EXPECT_THAT(ParseExpectations(FormatExpectations(expectations)),
              testing::ContainerEq(expectations));
  EXPECT_THAT(DescribeDifferences(expectations.at("svg/a.svg"), result), IsEmpty());
}

TEST(WptExpectations, EachDifferenceHasALine) {
  const WptExpectation expectation = {"OK",        "PASS gets worse", "FAIL gets better",
                                      "PASS gone", "PASS twice",      "FAIL twice"};
  const WptResult result{.status = WptFileStatus::Timeout,
                         .message = "slow",
                         .subtests = {{"gets worse", WptStatus::Fail, "why"},
                                      {"gets better", WptStatus::Pass, ""},
                                      {"twice", WptStatus::Pass, ""},
                                      {"twice", WptStatus::Pass, ""},
                                      {"new", WptStatus::Timeout, ""}},
                         .notes = {}};
  EXPECT_EQ(DescribeDifferences(expectation, result),
            "The file is TIMEOUT instead of OK: slow\n"
            "FAIL instead of PASS: gets worse: why\n"
            "PASS instead of FAIL: gets better\n"
            "PASS instead of FAIL: twice\n"
            "New subtest, TIMEOUT: new\n"
            "Missing subtest, expected PASS: gone\n");
}

TEST(WptExpectations, AnUnknownFileIsADifference) {
  EXPECT_EQ(DescribeDifferences({}, {.status = WptFileStatus::Ok}),
            "The file is OK instead of nothing\n");
}

}  // namespace
}  // namespace donner::script
