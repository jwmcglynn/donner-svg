/// @file
/// Runs the SVG tests of web-platform-tests that use testharness.js, and compares the result of
/// each subtest with `expected_results.txt`.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/script/tests/wpt/WptExpectations.h"
#include "donner/script/tests/wpt/WptScriptRunner.h"

namespace donner::script {
namespace {

constexpr std::string_view kExpectationsPath = "donner/script/tests/wpt/expected_results.txt";

constexpr std::string_view kHowToUpdate =
    "If this is right, write the expected results again:\n"
    "  UPDATE_WPT_EXPECTATIONS_DIR=$(bazel info workspace) bazel run "
    "//donner/script/tests/wpt:wpt_script_tests\n";

std::filesystem::path Root() {
  return Runfiles::instance().Rlocation("third_party/web-platform-tests");
}

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

/// Paths of the tests below the root, sorted.
const std::vector<std::string>& AllTests() {
  static const std::vector<std::string> kTests = [] {
    const std::filesystem::path root = Root();
    std::vector<std::string> result;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(root / "svg")) {
      if (entry.path().extension() == ".svg" &&
          ReadText(entry.path()).find("/resources/testharness.js") != std::string::npos) {
        result.push_back(entry.path().lexically_relative(root).generic_string());
      }
    }
    std::ranges::sort(result);
    return result;
  }();
  return kTests;
}

/// Where to write the expected results, or an empty path to compare with them.
std::filesystem::path UpdatePath() {
  const char* const directory = std::getenv("UPDATE_WPT_EXPECTATIONS_DIR");
  return directory != nullptr ? std::filesystem::path(directory) / kExpectationsPath
                              : std::filesystem::path();
}

/// Replace the expected results of one test. An empty expectation removes them.
void Update(const std::filesystem::path& path, const std::string& test,
            const WptExpectation& expectation) {
  WptExpectations expectations = ParseExpectations(ReadText(path));
  if (expectation.empty()) {
    expectations.erase(test);
  } else {
    expectations[test] = expectation;
  }
  std::ofstream(path, std::ios::binary) << FormatExpectations(expectations);
}

const WptExpectations& Expectations() {
  static const WptExpectations kExpectations =
      ParseExpectations(ReadText(Runfiles::instance().Rlocation(std::string(kExpectationsPath))));
  return kExpectations;
}

/// Print why subtests failed, for a run that is about one test.
void PrintDetails(const WptResult& result) {
  std::cout << result.status << " " << result.message << "\n";
  for (const std::string& note : result.notes) {
    std::cout << "note: " << note << "\n";
  }
  for (const WptSubtest& subtest : result.subtests) {
    std::cout << "  " << subtest.status << " " << subtest.name << ": " << subtest.message << "\n";
  }
}

/// What the runner cannot do for some tests. Any other note is a fault, such as a missing file.
const std::map<std::string, std::vector<std::string>>& ExpectedNotes() {
  static const std::map<std::string, std::vector<std::string>> kNotes = {
      // A script of the server, which waits before it answers.
      {"svg/interact/scripted/async-01.svg", {"Did not find log.py?sec=3&id=1"}},
      {"svg/interact/scripted/module-01.svg", {"Did not run a module"}},
  };
  return kNotes;
}

class WptScriptTest : public testing::TestWithParam<std::string> {};

std::string TestName(const testing::TestParamInfo<std::string>& info) {
  std::string name = info.param.substr(std::string_view("svg/").size());
  name.erase(name.rfind(".svg"));
  std::ranges::replace_if(
      name, [](unsigned char character) { return std::isalnum(character) == 0; }, '_');
  return name;
}

TEST_P(WptScriptTest, Subtests) {
  const std::string& test = GetParam();
  const WptResult result = RunWptScriptTest(Root(), test);
  if (std::getenv("DONNER_WPT_DETAILS") != nullptr) {
    PrintDetails(result);
  }
  const auto notes = ExpectedNotes().find(test);
  EXPECT_THAT(result.notes, testing::ElementsAreArray(notes != ExpectedNotes().end()
                                                          ? notes->second
                                                          : std::vector<std::string>()))
      << test;
  if (const std::filesystem::path path = UpdatePath(); !path.empty()) {
    Update(path, test, ExpectationOf(result));
    return;
  }
  const auto expectation = Expectations().find(test);
  const std::string differences = DescribeDifferences(
      expectation != Expectations().end() ? expectation->second : WptExpectation(), result);
  if (!differences.empty()) {
    ADD_FAILURE() << test << "\n" << differences << kHowToUpdate;
  }
}

INSTANTIATE_TEST_SUITE_P(Svg, WptScriptTest, testing::ValuesIn(AllTests()), TestName);

TEST(WptScriptTests, FindsAllTests) {
  EXPECT_THAT(AllTests(), testing::SizeIs(226));
}

TEST(WptScriptTests, EveryExpectationHasATest) {
  const std::set<std::string> tests(AllTests().begin(), AllTests().end());
  for (const auto& [test, expectation] : Expectations()) {
    if (tests.contains(test)) {
      continue;
    }
    if (const std::filesystem::path path = UpdatePath(); !path.empty()) {
      Update(path, test, {});
    } else {
      ADD_FAILURE() << "There is no test " << test << "\n" << kHowToUpdate;
    }
  }
}

}  // namespace
}  // namespace donner::script
