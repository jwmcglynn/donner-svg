#pragma once
/// @file

#include <string>

#include "donner/base/json/JsonValue.h"

namespace donner::json {

/// Formatting controls for \ref SerializeJson.
struct JsonSerializeOptions {
  int indent = -1;              //!< Spaces per level (clamped to 32), or negative for compact.
  bool sortObjectKeys = false;  //!< Emit object keys lexicographically when true.
};

/**
 * Serialize \p value to strict RFC 8259 UTF-8 JSON iteratively without exceptions.
 *
 * Non-finite floating-point values (`NaN`, `Infinity`) emit `null` so output remains valid JSON.
 * Integral `Type::Float` values emit a `.0` suffix so re-parsing preserves `Type::Float`.
 *
 * @param value Root value to serialize.
 * @param options Indentation and key-ordering options.
 * @return Serialized UTF-8 JSON text.
 */
[[nodiscard]] std::string SerializeJson(const JsonValue& value,
                                        const JsonSerializeOptions& options = {});

}  // namespace donner::json
