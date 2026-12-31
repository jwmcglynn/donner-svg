/// @file FailureSignalHandlerSymbols_tests.cc
/// Checks that a crash report on macOS names the function that crashed, and says when its function
/// names can be wrong.
/// `DONNER_TEST_HAS_LOCAL_SYMBOLS` is 0 in a program linked with `-Wl,-x`.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/base/FailureSignalHandler.h"

namespace donner {
namespace {

using testing::AllOf;
using testing::ContainsRegex;
using testing::HasSubstr;
using testing::Not;

int* volatile gNullData = nullptr;

__attribute__((noinline, no_sanitize("undefined"))) void WriteThroughNullPointer() {
  *gNullData = 1;
}

// The stack trace starts at this caller, because on macOS it does not list the function that
// received the signal.
__attribute__((noinline)) void CallFromLocalFunction() {
  WriteThroughNullPointer();
  // A use after the call keeps this function's frame in an optimized build.
  gNullData = nullptr;
}

#if DONNER_TEST_HAS_LOCAL_SYMBOLS
TEST(FailureSignalHandlerSymbolsDeathTest, NamesTheFunctionThatCrashed) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(
      {
        InstallFailureSignalHandler();
        CallFromLocalFunction();
      },
      ContainsRegex("Interrupted PC:  0x[^\n]*WriteThroughNullPointer\\(\\)"));
}

// ThreadSanitizer adds calls to the crashing function, and each one replaces the link register.
#if defined(__aarch64__) && !__has_feature(thread_sanitizer)
TEST(FailureSignalHandlerSymbolsDeathTest, NamesTheCallerFromTheLinkRegister) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(
      {
        InstallFailureSignalHandler();
        CallFromLocalFunction();
      },
      ContainsRegex("Link register:   0x[^\n]*CallFromLocalFunction\\(\\)"));
}
#endif
#endif

TEST(FailureSignalHandlerSymbolsDeathTest, SaysWhenNamesCanBeWrong) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
#if DONNER_TEST_HAS_LOCAL_SYMBOLS
  const auto expected = AllOf(ContainsRegex("Stack trace:\n.*CallFromLocalFunction\\(\\)"),
                              Not(HasSubstr("has no local symbols")));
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
