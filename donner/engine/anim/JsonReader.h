#pragma once
/// @file

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Utils.h"
#include "donner/engine/anim/AnimLimits.h"

namespace donner::engine {

/**
 * Immutable-after-parse JSON DOM node produced by \ref ParseAnimJson.
 *
 * Exception-free and bounded by \ref AnimLimits.
 */
class AnimJsonValue {
public:
  /// Ordered key-value member inside a JSON object.
  struct Member;

  /// RFC 8259 value category.
  enum class Type : std::uint8_t {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object,
  };

  /// Array element storage.
  using Array = std::vector<AnimJsonValue>;
  /// Object member storage.
  using Object = std::vector<Member>;

  /// Constructs JSON `null`.
  AnimJsonValue();
  /// Copy constructor.
  AnimJsonValue(const AnimJsonValue& other);
  /// Move constructor.
  AnimJsonValue(AnimJsonValue&& other) noexcept;
  /// Copy assignment operator.
  AnimJsonValue& operator=(const AnimJsonValue& other);
  /// Move assignment operator.
  AnimJsonValue& operator=(AnimJsonValue&& other) noexcept;
  /// Destructor.
  ~AnimJsonValue();
  /// Constructs a JSON boolean.
  explicit AnimJsonValue(bool value);
  /// Constructs a JSON finite number.
  explicit AnimJsonValue(double value);
  /// Constructs a JSON UTF-8 string.
  explicit AnimJsonValue(std::string value);
  /// Constructs a JSON array.
  explicit AnimJsonValue(Array value);
  /// Constructs a JSON object.
  explicit AnimJsonValue(Object value);

  /// Returns the value's JSON type.
  [[nodiscard]] Type type() const { return static_cast<Type>(storage_.index()); }
  /// Returns true when `null`.
  [[nodiscard]] bool isNull() const { return std::holds_alternative<std::monostate>(storage_); }
  /// Returns true when boolean.
  [[nodiscard]] bool isBool() const { return std::holds_alternative<bool>(storage_); }
  /// Returns true when numeric.
  [[nodiscard]] bool isNumber() const { return std::holds_alternative<double>(storage_); }
  /// Returns true when string.
  [[nodiscard]] bool isString() const { return std::holds_alternative<std::string>(storage_); }
  /// Returns true when array.
  [[nodiscard]] bool isArray() const { return std::holds_alternative<Array>(storage_); }
  /// Returns true when object.
  [[nodiscard]] bool isObject() const { return std::holds_alternative<Object>(storage_); }

  /// Returns pointer to boolean value or nullptr.
  [[nodiscard]] const bool* asBool() const UTILS_LIFETIME_BOUND {
    return std::get_if<bool>(&storage_);
  }
  /// Returns pointer to double value or nullptr.
  [[nodiscard]] const double* asNumber() const UTILS_LIFETIME_BOUND {
    return std::get_if<double>(&storage_);
  }
  /// Returns pointer to string value or nullptr.
  [[nodiscard]] const std::string* asString() const UTILS_LIFETIME_BOUND {
    return std::get_if<std::string>(&storage_);
  }
  /// Returns pointer to array elements or nullptr.
  [[nodiscard]] const Array* asArray() const UTILS_LIFETIME_BOUND {
    return std::get_if<Array>(&storage_);
  }
  /// Returns mutable pointer to array elements or nullptr.
  [[nodiscard]] Array* asArray() UTILS_LIFETIME_BOUND { return std::get_if<Array>(&storage_); }
  /// Returns pointer to object members or nullptr.
  [[nodiscard]] const Object* asObject() const UTILS_LIFETIME_BOUND {
    return std::get_if<Object>(&storage_);
  }
  /// Returns mutable pointer to object members or nullptr.
  [[nodiscard]] Object* asObject() UTILS_LIFETIME_BOUND { return std::get_if<Object>(&storage_); }

  /// Looks up the last member matching \p key in a JSON object, or nullptr.
  [[nodiscard]] const AnimJsonValue* find(std::string_view key) const UTILS_LIFETIME_BOUND;

private:
  std::variant<std::monostate, bool, double, std::string, Array, Object> storage_;
};

/// Key-value member in a JSON object.
struct AnimJsonValue::Member {
  std::string key;      ///< Unescaped UTF-8 member key.
  AnimJsonValue value;  ///< Member value.
};

inline AnimJsonValue::AnimJsonValue() : storage_(std::monostate{}) {}
inline AnimJsonValue::AnimJsonValue(const AnimJsonValue& other) = default;
inline AnimJsonValue::AnimJsonValue(AnimJsonValue&& other) noexcept = default;
inline AnimJsonValue& AnimJsonValue::operator=(const AnimJsonValue& other) = default;
inline AnimJsonValue& AnimJsonValue::operator=(AnimJsonValue&& other) noexcept = default;
inline AnimJsonValue::~AnimJsonValue() = default;
inline AnimJsonValue::AnimJsonValue(bool value) : storage_(value) {}
inline AnimJsonValue::AnimJsonValue(double value) : storage_(value) {}
inline AnimJsonValue::AnimJsonValue(std::string value) : storage_(std::move(value)) {}
inline AnimJsonValue::AnimJsonValue(Array value) : storage_(std::move(value)) {}
inline AnimJsonValue::AnimJsonValue(Object value) : storage_(std::move(value)) {}

/// Iteratively parses untrusted UTF-8 JSON under \p limits without exceptions or recursion.
[[nodiscard]] Expected<AnimJsonValue, AnimError> ParseAnimJson(std::string_view input,
                                                               const AnimLimits& limits = {});

}  // namespace donner::engine
