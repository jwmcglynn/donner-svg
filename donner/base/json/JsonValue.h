#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Utils.h"

namespace donner::json {

/**
 * Exception-free, insertion-ordered JSON value matching RFC 8259 plus exact 64-bit integer
 * storage.
 *
 * Designed as a bounded replacement for third-party DOM parsers across Donner, tools, and tests.
 */
class JsonValue {
public:
  /// Ordered key-value entry in a JSON object.
  struct Member;

  /// Kind discriminator for stored JSON values.
  enum class Type : std::uint8_t {
    Null,
    Bool,
    Integer,
    Unsigned,
    Float,
    String,
    Array,
    Object,
  };

  /// Insertion-ordered object member storage.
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
  /// Constructs a JSON signed 64-bit integer value.
  explicit JsonValue(std::int64_t value);
  /// Constructs a JSON unsigned 64-bit integer value.
  explicit JsonValue(std::uint64_t value);
  /// Constructs a JSON floating-point value.
  explicit JsonValue(double value);
  /// Constructs a JSON UTF-8 string value.
  explicit JsonValue(std::string value);
  /// Constructs a JSON array value.
  explicit JsonValue(Array value);
  /// Constructs a JSON object value.
  explicit JsonValue(Object value);

  /// Constructs an empty JSON array.
  [[nodiscard]] static JsonValue MakeArray();
  /// Constructs an empty JSON object.
  [[nodiscard]] static JsonValue MakeObject();

  /// Returns the stored value kind.
  [[nodiscard]] Type type() const { return static_cast<Type>(storage_.index()); }
  /// Returns true when the value is `null`.
  [[nodiscard]] bool isNull() const { return type() == Type::Null; }
  /// Returns true when the value is a boolean.
  [[nodiscard]] bool isBool() const { return type() == Type::Bool; }
  /// Returns true when the value is a signed integer (`std::int64_t`).
  [[nodiscard]] bool isInteger() const { return type() == Type::Integer; }
  /// Returns true when the value is an unsigned integer (`std::uint64_t`).
  [[nodiscard]] bool isUnsigned() const { return type() == Type::Unsigned; }
  /// Returns true when the value is a floating-point number (`double`).
  [[nodiscard]] bool isFloat() const { return type() == Type::Float; }
  /// Returns true when the value is any numeric kind (integer, unsigned, or float).
  [[nodiscard]] bool isNumber() const {
    const Type kind = type();
    return kind == Type::Integer || kind == Type::Unsigned || kind == Type::Float;
  }
  /// Returns true when the value is a string.
  [[nodiscard]] bool isString() const { return type() == Type::String; }
  /// Returns true when the value is an array.
  [[nodiscard]] bool isArray() const { return type() == Type::Array; }
  /// Returns true when the value is an object.
  [[nodiscard]] bool isObject() const { return type() == Type::Object; }

  /// Returns the boolean value pointer if stored as \ref Type::Bool.
  [[nodiscard]] const bool* asBool() const UTILS_LIFETIME_BOUND {
    return std::get_if<bool>(&storage_);
  }
  /// Returns the signed integer pointer if stored as \ref Type::Integer.
  [[nodiscard]] const std::int64_t* asInteger() const UTILS_LIFETIME_BOUND {
    return std::get_if<std::int64_t>(&storage_);
  }
  /// Returns the unsigned integer pointer if stored as \ref Type::Unsigned.
  [[nodiscard]] const std::uint64_t* asUnsigned() const UTILS_LIFETIME_BOUND {
    return std::get_if<std::uint64_t>(&storage_);
  }
  /// Returns the floating-point pointer if stored as \ref Type::Float.
  [[nodiscard]] const double* asFloat() const UTILS_LIFETIME_BOUND {
    return std::get_if<double>(&storage_);
  }
  /// Returns the string pointer if stored as \ref Type::String.
  [[nodiscard]] const std::string* asString() const UTILS_LIFETIME_BOUND {
    return std::get_if<std::string>(&storage_);
  }
  /// Returns the array pointer if stored as \ref Type::Array.
  [[nodiscard]] const Array* asArray() const UTILS_LIFETIME_BOUND {
    return std::get_if<Array>(&storage_);
  }
  /// Returns mutable array pointer if stored as \ref Type::Array.
  [[nodiscard]] Array* asArray() UTILS_LIFETIME_BOUND { return std::get_if<Array>(&storage_); }
  /// Returns the object pointer if stored as \ref Type::Object.
  [[nodiscard]] const Object* asObject() const UTILS_LIFETIME_BOUND {
    return std::get_if<Object>(&storage_);
  }
  /// Returns mutable object pointer if stored as \ref Type::Object.
  [[nodiscard]] Object* asObject() UTILS_LIFETIME_BOUND { return std::get_if<Object>(&storage_); }

  /// Converts any numeric kind to `double`, or returns `std::nullopt` for non-numbers.
  [[nodiscard]] std::optional<double> toDouble() const;
  /// Returns an exact `std::int64_t` if the value is an integer fitting in signed 64 bits.
  [[nodiscard]] std::optional<std::int64_t> toInt64() const;
  /// Returns an exact `std::uint64_t` if the value is an integer fitting in unsigned 64 bits.
  [[nodiscard]] std::optional<std::uint64_t> toUInt64() const;

  /**
   * Look up the last member matching \p key in a JSON object.
   *
   * @param key Unescaped UTF-8 member name.
   * @return Pointer to the member value, or `nullptr` if not an object or not found.
   */
  [[nodiscard]] const JsonValue* find(std::string_view key) const UTILS_LIFETIME_BOUND;

  /// Mutable lookup for the last member matching \p key in a JSON object.
  [[nodiscard]] JsonValue* findMutable(std::string_view key) UTILS_LIFETIME_BOUND;

  /// Returns true if this is an object containing \p key.
  [[nodiscard]] bool contains(std::string_view key) const { return find(key) != nullptr; }

  /**
   * Insert or replace \p key on an object value, preserving insertion order when replacing.
   *
   * @param key Member name.
   * @param value New member value.
   * @return True if this value is an object and the member was written.
   */
  bool set(std::string key, JsonValue value);

  /**
   * Remove all members matching \p key from an object value.
   *
   * @param key Member name.
   * @return Number of removed members.
   */
  std::size_t erase(std::string_view key);

  /// Structural equality across JSON types (integers compare numerically across signed/unsigned;
  /// `-0.0 == 0.0`, `NaN != NaN`, and objects compare members in insertion order).
  friend bool operator==(const JsonValue& lhs, const JsonValue& rhs);

private:
  // INVARIANT: Destruction, copy, and equality recurse over container depth; callers parsing
  // untrusted input must bound nesting via JsonLimits::maxDepth to avoid stack overflow.
  std::variant<std::monostate, bool, std::int64_t, std::uint64_t, double, std::string, Array,
               Object>
      storage_;
};

/// Stream formatter for \ref JsonValue::Type.
inline std::ostream& operator<<(std::ostream& os, JsonValue::Type type) {
  switch (type) {
    case JsonValue::Type::Null: return os << "Null";
    case JsonValue::Type::Bool: return os << "Bool";
    case JsonValue::Type::Integer: return os << "Integer";
    case JsonValue::Type::Unsigned: return os << "Unsigned";
    case JsonValue::Type::Float: return os << "Float";
    case JsonValue::Type::String: return os << "String";
    case JsonValue::Type::Array: return os << "Array";
    case JsonValue::Type::Object: return os << "Object";
  }
  return os << "Unknown";
}

/// Ordered key-value entry in a JSON object.
struct JsonValue::Member {
  std::string key;  //!< Unescaped UTF-8 object key.
  JsonValue value;  //!< Member value.

  /// Equality between object members.
  friend bool operator==(const Member& lhs, const Member& rhs) = default;
};

inline JsonValue::JsonValue() : storage_(std::monostate{}) {}
inline JsonValue::JsonValue(const JsonValue& other) = default;
inline JsonValue::JsonValue(JsonValue&& other) noexcept = default;
inline JsonValue& JsonValue::operator=(const JsonValue& other) = default;
inline JsonValue& JsonValue::operator=(JsonValue&& other) noexcept = default;
inline JsonValue::~JsonValue() = default;
inline JsonValue::JsonValue(bool value) : storage_(value) {}
inline JsonValue::JsonValue(std::int64_t value) : storage_(value) {}
inline JsonValue::JsonValue(std::uint64_t value) : storage_(value) {}
inline JsonValue::JsonValue(double value) : storage_(value) {}
inline JsonValue::JsonValue(std::string value) : storage_(std::move(value)) {}
inline JsonValue::JsonValue(Array value) : storage_(std::move(value)) {}
inline JsonValue::JsonValue(Object value) : storage_(std::move(value)) {}
inline JsonValue JsonValue::MakeArray() {
  return JsonValue(Array{});
}
inline JsonValue JsonValue::MakeObject() {
  return JsonValue(Object{});
}

inline std::optional<double> JsonValue::toDouble() const {
  if (const auto* v = std::get_if<double>(&storage_)) {
    return *v;
  }
  if (const auto* v = std::get_if<std::int64_t>(&storage_)) {
    return static_cast<double>(*v);
  }
  if (const auto* v = std::get_if<std::uint64_t>(&storage_)) {
    return static_cast<double>(*v);
  }
  return std::nullopt;
}

inline std::optional<std::int64_t> JsonValue::toInt64() const {
  if (const auto* v = std::get_if<std::int64_t>(&storage_)) {
    return *v;
  }
  if (const auto* v = std::get_if<std::uint64_t>(&storage_)) {
    if (*v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      return static_cast<std::int64_t>(*v);
    }
  }
  return std::nullopt;
}

inline std::optional<std::uint64_t> JsonValue::toUInt64() const {
  if (const auto* v = std::get_if<std::uint64_t>(&storage_)) {
    return *v;
  }
  if (const auto* v = std::get_if<std::int64_t>(&storage_)) {
    if (*v >= 0) {
      return static_cast<std::uint64_t>(*v);
    }
  }
  return std::nullopt;
}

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

inline JsonValue* JsonValue::findMutable(std::string_view key) UTILS_LIFETIME_BOUND {
  Object* object = asObject();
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

inline bool JsonValue::set(std::string key, JsonValue value) {
  Object* object = asObject();
  if (object == nullptr) {
    return false;
  }
  if (JsonValue* existing = findMutable(key)) {
    *existing = std::move(value);
    return true;
  }
  object->push_back(Member{.key = std::move(key), .value = std::move(value)});
  return true;
}

inline std::size_t JsonValue::erase(std::string_view key) {
  Object* object = asObject();
  if (object == nullptr) {
    return 0;
  }
  std::size_t removed = 0;
  std::size_t writeIdx = 0;
  for (std::size_t readIdx = 0; readIdx < object->size(); ++readIdx) {
    if ((*object)[readIdx].key == key) {
      ++removed;
      continue;
    }
    if (writeIdx != readIdx) {
      (*object)[writeIdx] = std::move((*object)[readIdx]);
    }
    ++writeIdx;
  }
  object->resize(writeIdx);
  return removed;
}

inline bool operator==(const JsonValue& lhs, const JsonValue& rhs) {
  if (lhs.isInteger() && rhs.isUnsigned()) {
    const std::int64_t l = *lhs.asInteger();
    return l >= 0 && static_cast<std::uint64_t>(l) == *rhs.asUnsigned();
  }
  if (lhs.isUnsigned() && rhs.isInteger()) {
    const std::int64_t r = *rhs.asInteger();
    return r >= 0 && *lhs.asUnsigned() == static_cast<std::uint64_t>(r);
  }
  if (lhs.type() != rhs.type()) {
    return false;
  }
  return lhs.storage_ == rhs.storage_;
}

}  // namespace donner::json
