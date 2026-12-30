/// @file
/// Takes two wait limits of every Geode device in a test from the time the test has left: the
/// default queue-idle stall bound and the total time of a snapshot capture. Neither gets shorter
/// than in the product, and no other limit changes. Linking this library into the test is enough;
/// it has no API.
///
/// A renderer that a test constructs without a device creates its own, so the test cannot set
/// limits on that device. A machine that is short of time then fails the test at a product limit,
/// although the GPU still works.

#include <algorithm>
#include <chrono>

#include "donner/svg/renderer/geode/GeodeDevice.h"
#include "donner/svg/renderer/geode/tests/SharedGeodeTestDevice.h"

namespace donner::geode {
namespace {

/// Limit of a wait that starts now: what the test can give it, and at least the product limit, also
/// when the test has less time left than that.
/// @param productLimit Limit of that wait outside tests.
std::chrono::milliseconds TestGpuWaitLimit(std::chrono::milliseconds productLimit) {
  return std::max(productLimit, TestFrameStallBound());
}

[[maybe_unused]] const bool kTestGpuWaitLimitInstalled = [] {
  GeodeDevice::SetWaitLimitForTesting(&TestGpuWaitLimit);
  return true;
}();

}  // namespace
}  // namespace donner::geode
