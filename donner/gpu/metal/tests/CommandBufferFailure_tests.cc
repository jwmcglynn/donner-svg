/// @file
/// The message of a failed Metal command buffer, from the values Metal reports for it.

#include "donner/gpu/metal/CommandBufferFailure.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <string>

namespace donner::gpu::metal {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::StrEq;

/// A buffer that hung after 632.5 ms on the GPU, with every value recorded.
CommandBufferFailure HungBuffer() {
  return CommandBufferFailure{.serial = 73,
                              .bufferIndex = 5,
                              .error = "Caused GPU Hang Error",
                              .gpuStartSeconds = 100.25,
                              .gpuEndSeconds = 100.8825,
                              .kernelStartSeconds = 100.0,
                              .kernelEndSeconds = 100.125,
                              .encoders = {.render = 12, .compute = 3, .blit = 1}};
}

/// The description of \p failure alone. @param failure Buffer to describe.
std::string Describe(const CommandBufferFailure& failure) {
  std::string failures;
  AppendCommandBufferFailure(failures, failure);
  return failures;
}

/// The description of a hung buffer with these GPU times.
/// @param startSeconds GPU start. @param endSeconds GPU end.
std::string DescribeWithGpuTimes(double startSeconds, double endSeconds) {
  CommandBufferFailure failure = HungBuffer();
  failure.gpuStartSeconds = startSeconds;
  failure.gpuEndSeconds = endSeconds;
  return Describe(failure);
}

TEST(CommandBufferFailureTest, GivesTheTimesAndTheEncoders) {
  EXPECT_THAT(Describe(HungBuffer()),
              StrEq("submission 73, command buffer 5: Caused GPU Hang Error [GPU time 632.500 ms, "
                    "kernel scheduling time 125.000 ms, encoders: 12 render, 3 compute, 1 blit]"));
}

TEST(CommandBufferFailureTest, SaysThatMetalGaveNoTimes) {
  CommandBufferFailure failure;
  failure.error = "Ignored";
  EXPECT_THAT(
      Describe(failure),
      StrEq("submission 0, command buffer 0: Ignored [GPU time unknown (Metal gave no times), "
            "kernel scheduling time unknown (Metal gave no times), encoders: 0 render, 0 "
            "compute, 0 blit]"));
}

TEST(CommandBufferFailureTest, GivesATimeTooShortToMeasureAsZero) {
  EXPECT_THAT(DescribeWithGpuTimes(100.25, 100.25), HasSubstr("[GPU time 0.000 ms, "));
}

TEST(CommandBufferFailureTest, NeverTurnsUnusableTimesIntoADuration) {
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  constexpr double kNotANumber = std::numeric_limits<double>::quiet_NaN();

  EXPECT_THAT(DescribeWithGpuTimes(100.25, 0.0),
              HasSubstr("[GPU time unknown (Metal gave start 100.25 s and end 0 s), "));
  EXPECT_THAT(DescribeWithGpuTimes(0.0, 100.25),
              HasSubstr("[GPU time unknown (Metal gave start 0 s and end 100.25 s), "));
  EXPECT_THAT(DescribeWithGpuTimes(100.25, 100.0),
              HasSubstr("[GPU time unknown (Metal gave start 100.25 s and end 100 s), "));
  EXPECT_THAT(DescribeWithGpuTimes(-2.0, -1.0),
              HasSubstr("[GPU time unknown (Metal gave start -2 s and end -1 s), "));
  EXPECT_THAT(DescribeWithGpuTimes(100.25, kInfinity),
              HasSubstr("[GPU time unknown (Metal gave start 100.25 s and end inf s), "));
  EXPECT_THAT(DescribeWithGpuTimes(kNotANumber, 100.25),
              HasSubstr("[GPU time unknown (Metal gave start nan s and end 100.25 s), "));
}

TEST(CommandBufferFailureTest, KeepsTheFailureOfEachBufferInTheSubmission) {
  CommandBufferFailure later = HungBuffer();
  later.bufferIndex = 6;
  later.error = "Ignored";

  std::string failures = Describe(HungBuffer());
  AppendCommandBufferFailure(failures, later);

  EXPECT_THAT(failures, Eq(Describe(HungBuffer()) + "; " + Describe(later)));
}

}  // namespace
}  // namespace donner::gpu::metal
