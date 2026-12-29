#include "donner/script/tests/wpt/WptExpectations.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <sstream>

namespace donner::script {

namespace {

constexpr std::string_view kHeader =
    "# Results of the SVG tests of web-platform-tests that use testharness.js. For each file, its\n"
    "# status and then the status and name of each subtest. FAIL is what Donner does today, and "
    "not\n"
    "# what it should do.\n"
    "#\n"
    "# Do not edit this by hand. To write it again:\n"
    "#   UPDATE_WPT_EXPECTATIONS_DIR=$(bazel info workspace) bazel run "
    "//donner/script/tests/wpt:wpt_script_tests\n";

constexpr std::string_view kIndent = "  ";

std::string ToText(const auto& value) {
  std::ostringstream stream;
  stream << value;
  return stream.str();
}

/// Write a name in one line.
std::string Escape(std::string_view name) {
  std::string result;
  for (const char character : name) {
    if (character == '\\') {
      result += "\\\\";
    } else if (character == '\n') {
      result += "\\n";
    } else if (character == '\r') {
      result += "\\r";
    } else {
      result += character;
    }
  }
  return result;
}

std::string LineOf(const WptSubtest& subtest) {
  return ToText(subtest.status) + " " + Escape(subtest.name);
}

/// The statuses that subtests with the same name have, in their order.
using StatusesByName = std::map<std::string, std::vector<std::string>, std::less<>>;

StatusesByName StatusesOf(const WptExpectation& expectation) {
  StatusesByName result;
  for (std::size_t i = 1; i < expectation.size(); ++i) {
    const std::string& line = expectation[i];
    const std::size_t space = std::min(line.find(' '), line.size() - 1);
    result[line.substr(space + 1)].push_back(line.substr(0, space));
  }
  return result;
}

std::string MessageSuffix(std::string_view message) {
  return message.empty() ? std::string() : ": " + Escape(message);
}

}  // namespace

WptExpectation ExpectationOf(const WptResult& result) {
  WptExpectation lines = {ToText(result.status)};
  std::ranges::transform(result.subtests, std::back_inserter(lines), &LineOf);
  return lines;
}

WptExpectations ParseExpectations(std::string_view text) {
  WptExpectations result;
  WptExpectation* current = nullptr;
  while (!text.empty()) {
    const std::size_t length = std::min(text.find('\n'), text.size());
    const std::string_view line = text.substr(0, length);
    text.remove_prefix(std::min(length + 1, text.size()));
    if (line.starts_with(kIndent)) {
      if (current != nullptr) {
        current->emplace_back(line.substr(kIndent.size()));
      }
    } else if (const std::size_t colon = line.rfind(": ");
               !line.starts_with('#') && colon != std::string_view::npos) {
      current = &result[std::string(line.substr(0, colon))];
      *current = {std::string(line.substr(colon + 2))};
    }
  }
  return result;
}

std::string FormatExpectations(const WptExpectations& expectations) {
  std::string result(kHeader);
  for (const auto& [path, lines] : expectations) {
    result += "\n" + path + ": " + lines.front() + "\n";
    for (std::size_t i = 1; i < lines.size(); ++i) {
      result += std::string(kIndent) + lines[i] + "\n";
    }
  }
  return result;
}

std::string DescribeDifferences(const WptExpectation& expectation, const WptResult& result) {
  std::string text;
  const std::string status = ToText(result.status);
  const std::string expectedStatus = expectation.empty() ? "nothing" : expectation.front();
  if (status != expectedStatus) {
    text += "The file is " + status + " instead of " + expectedStatus +
            MessageSuffix(result.message) + "\n";
  }

  StatusesByName expected = StatusesOf(expectation);
  for (const WptSubtest& subtest : result.subtests) {
    const std::string actual = ToText(subtest.status);
    const std::string name = Escape(subtest.name);
    const auto it = expected.find(name);
    if (it == expected.end()) {
      text += "New subtest, " + actual + ": " + name + MessageSuffix(subtest.message) + "\n";
      continue;
    }
    if (it->second.front() != actual) {
      text += actual + " instead of " + it->second.front() + ": " + name +
              MessageSuffix(subtest.message) + "\n";
    }
    it->second.erase(it->second.begin());
    if (it->second.empty()) {
      expected.erase(it);
    }
  }
  for (const auto& [name, statuses] : expected) {
    text += "Missing subtest, expected " + statuses.front() + ": " + name + "\n";
  }
  return text;
}

}  // namespace donner::script
