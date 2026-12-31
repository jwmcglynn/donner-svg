/// @file FailureSignalHandlerSymbols_tests.cc
/// Checks that a stack trace on macOS says when its function names can be wrong.
/// `DONNER_TEST_HAS_LOCAL_SYMBOLS` is 0 in a program linked with `-Wl,-x`.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/base/FailureSignalHandler.h"

namespace donner {
namespace {

using testing::AllOf;
using testing::HasSubstr;
using testing::Not;

int* volatile gNullData = nullptr;

__attribute__((noinline, no_sanitize("undefined"))) void WriteThroughNullPointer() {
  *gNullData = 1;
}

// The stack trace is checked for this caller, because on macOS it does not list the function that
// received the signal.
__attribute__((noinline)) void CallFromLocalFunction() {
  WriteThroughNullPointer();
  // A use after the call keeps this function's frame in an optimized build.
  gNullData = nullptr;
}

TEST(FailureSignalHandlerSymbolsDeathTest, SaysWhenNamesCanBeWrong) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
#if DONNER_TEST_HAS_LOCAL_SYMBOLS
  const auto expected =
      AllOf(HasSubstr("CallFromLocalFunction()"), Not(HasSubstr("has no local symbols")));
#else
  const auto expected =
      AllOf(Not(HasSubstr("CallFromLocalFunction()")), HasSubstr("has no local symbols"));
#endif

  EXPECT_DEATH(
      {
        InstallFailureSignalHandler();
        CallFromLocalFunction();
      },
      expected);
}

}  // namespace
}  // namespace donner
