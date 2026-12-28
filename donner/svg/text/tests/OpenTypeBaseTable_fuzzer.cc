#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>

#include "donner/svg/text/OpenTypeBaseTable.h"

namespace donner::svg {

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
///
/// The input is a whole `BASE` table. Every coordinate that the parser returns must fit the signed
/// 16-bit field that it came from.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const OpenTypeBaseMetrics metrics = ParseOpenTypeBaseTable(std::span<const uint8_t>(data, size));
  for (const std::optional<int>& coordinate :
       {metrics.ideographic, metrics.ideographicOver, metrics.icfBottom, metrics.icfTop,
        metrics.hanging, metrics.mathematical}) {
    if (coordinate && (*coordinate < std::numeric_limits<int16_t>::min() ||
                       *coordinate > std::numeric_limits<int16_t>::max())) {
      std::abort();
    }
  }
  for (const int unitsPerEm : {0, 1000, std::numeric_limits<int>::max()}) {
    (void)ComputeCentralBaseline(metrics, unitsPerEm);
  }
  return 0;
}

}  // namespace donner::svg
