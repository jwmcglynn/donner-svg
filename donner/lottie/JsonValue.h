#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Utils.h"

namespace donner::lottie {

/**
 * Immutable-after-parse JSON value produced by \ref ParseJson.
 *
 * Designed as an exception-free, bounded replacement for third-party DOM parsers.
 */
class JsonValue {
public:
  /// Ordered key-value entry in a JSON object.
  struct Member;

  /// Kind discriminator matching RFC 8259 value types.
  enum class Type : std::uint8_t {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object,
  };

  /// Object member storage.
  using Object = std::vector<Member>;
  /// Array element storage.
  using Array = std::vector<JsonValue>;

  /// Constructs a JSON `null` value.
  JsonValue();
  /// Copy constructor.
  JsonValue(const JsonValue& other);
  /// Move constructor.
  JsonValue(JsonValue&& other) noexcept;
  /// Copy assignment operator.
  JsonValue& operator=(const JsonValue& other);
  /// Move assignment operator.
  JsonValue& operator=(JsonValue&& other) noexcept;
  /// Destructor.
  ~JsonValue();
  /// Constructs a JSON boolean value.
  explicit JsonValue(bool value);
  /// Constructs a JSON finite number value.
  explicit JsonValue(double value);
  /// Constructs a JSON UTF-8 string value.
  explicit JsonValue(std::string value);
  /// Constructs a JSON array value.
  explicit JsonValue(Array value);
  /// Constructs a JSON object value.
  explicit JsonValue(Object value);

  /// Returns the value's JSON type.
  [[nodiscard]] Type type() const { return static_cast<Type>(storage_.index()); }
  /// Returns true when the value is `null`.
  [[nodiscard]] bool isNull() const { return std::holds_alternative<std::monostate>(storage_); }
  /// Returns true when the value is a boolean.
  [[nodiscard]] bool isBool() const { return std::holds_alternative<bool>(storage_); }
  /// Returns true when the value is a number.
  [[nodiscard]] bool isNumber() const { return std::holds_alternative<double>(storage_); }
  /// Returns true when the value is a string.
  [[nodiscard]] bool isString() const { return std::holds_alternative<std::string>(storage_); }
  /// Returns true when the value is an array.
  [[nodiscard]] bool isArray() const { return std::holds_alternative<Array>(storage_); }
  /// Returns true when the value is an object.
  [[nodiscard]] bool isObject() const { return std::holds_alternative<Object>(storage_); }

  /// Returns the boolean value if present.
  [[nodiscard]] const bool* asBool() const UTILS_LIFETIME_BOUND {
    return std::get_if<bool>(&storage_);
  }
  /// Returns the numeric value if present.
  [[nodiscard]] const double* asNumber() const UTILS_LIFETIME_BOUND {
    return std::get_if<double>(&storage_);
  }
  /// Returns the string value if present.
  [[nodiscard]] const std::string* asString() const UTILS_LIFETIME_BOUND {
    return std::get_if<std::string>(&storage_);
  }
  /// Returns the array elements if present.
  [[nodiscard]] const Array* asArray() const UTILS_LIFETIME_BOUND {
    return std::get_if<Array>(&storage_);
  }
  /// Returns mutable array elements if present.
  [[nodiscard]] Array* asArray() UTILS_LIFETIME_BOUND { return std::get_if<Array>(&storage_); }
  /// Returns the object members if present.
  [[nodiscard]] const Object* asObject() const UTILS_LIFETIME_BOUND {
    return std::get_if<Object>(&storage_);
  }
  /// Returns mutable object members if present.
  [[nodiscard]] Object* asObject() UTILS_LIFETIME_BOUND { return std::get_if<Object>(&storage_); }

  /**
   * Look up the last member matching \p key in a JSON object.
   *
   * @param key Unescaped UTF-8 member name.
   * @return Pointer to the member value, or `nullptr` if not an object or not found.
   */
  [[nodiscard]] const JsonValue* find(std::string_view key) const UTILS_LIFETIME_BOUND;

private:
  std::variant<std::monostate, bool, double, std::string, Array, Object> storage_;
};

/// Ordered key-value entry in a JSON object.
struct JsonValue::Member {
  std::string key;  //!< Unescaped UTF-8 object key.
  JsonValue value;  //!< Member value.
};

inline JsonValue::JsonValue() : storage_(std::monostate{}) {}
inline JsonValue::JsonValue(const JsonValue& other) = default;
inline JsonValue::JsonValue(JsonValue&& other) noexcept = default;
inline JsonValue& JsonValue::operator=(const JsonValue& other) = default;
inline JsonValue& JsonValue::operator=(JsonValue&& other) noexcept = default;
inline JsonValue::~JsonValue() = default;
inline JsonValue::JsonValue(bool value) : storage_(value) {}
inline JsonValue::JsonValue(double value) : storage_(value) {}
inline JsonValue::JsonValue(std::string value) : storage_(std::move(value)) {}
inline JsonValue::JsonValue(Array value) : storage_(std::move(value)) {}
inline JsonValue::JsonValue(Object value) : storage_(std::move(value)) {}

inline const JsonValue* JsonValue::find(std::string_view key) const UTILS_LIFETIME_BOUND {
  const Object* object = asObject();
  if (object == nullptr) {
    return nullptr;
  }
  for (auto it = object->rbegin(); it != object->rend(); ++it) {
    if (it->key == key) {
      return &it->value;
    }
  }
  return nullptr;
}

}  // namespace donner::lottie
