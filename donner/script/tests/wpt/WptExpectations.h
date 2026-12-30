#pragma once
/// @file

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "donner/script/tests/wpt/WptScriptRunner.h"

namespace donner::script {

/// Expected result of one test file: its status, and then one line such as `PASS name` for each
/// subtest.
using WptExpectation = std::vector<std::string>;

/// Expected results of all test files, by path.
using WptExpectations = std::map<std::string, WptExpectation, std::less<>>;

/// Get the lines that expect exactly \p result.
WptExpectation ExpectationOf(const WptResult& result);

/// Read the text of \ref FormatExpectations. Lines that start with `#` are comments.
WptExpectations ParseExpectations(std::string_view text);

/// Write expected results as the text of a file.
std::string FormatExpectations(const WptExpectations& expectations);

/**
 * Compare a result with what is expected.
 *
 * @param expectation What is expected.
 * @param result What the test file reported.
 * @return A line for each difference, or an empty text if there is none.
 */
std::string DescribeDifferences(const WptExpectation& expectation, const WptResult& result);

}  // namespace donner::script
