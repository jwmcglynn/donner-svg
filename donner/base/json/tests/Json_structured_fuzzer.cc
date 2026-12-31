#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "donner/base/Utils.h"
#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonSerializer.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (size > 65536u) {
    return 0;
  }
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  donner::json::JsonLimits limits;
  limits.maxBytes = 65536u;
  limits.maxDepth = 32u;
  limits.maxNodes = 4096u;
  limits.maxStringBytes = 16384u;
  limits.maxTotalStringBytes = 32768u;

  const donner::json::JsonResult parsed = donner::json::ParseJson(input, limits);
  const auto* root = std::get_if<donner::json::JsonValue>(&parsed);
  if (root == nullptr) {
    return 0;
  }

  const std::string compact = donner::json::SerializeJson(*root);
  donner::json::JsonLimits reparseLimits = limits;
  reparseLimits.maxBytes = std::max(limits.maxBytes, compact.size());
  const donner::json::JsonResult reparsed = donner::json::ParseJson(compact, reparseLimits);
  const auto* roundTripped = std::get_if<donner::json::JsonValue>(&reparsed);
  UTILS_RELEASE_ASSERT_MSG(roundTripped != nullptr, "Serialized JSON must re-parse cleanly");
  UTILS_RELEASE_ASSERT_MSG(*roundTripped == *root, "Serialized JSON must round-trip identically");
  return 0;
}
