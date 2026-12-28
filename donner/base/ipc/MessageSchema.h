#pragma once
/// @file
///
/// Declares what a message looks like on the wire.
///
/// A message is an aggregate with a static `Fields()` function that lists its members in wire
/// order. A message that is sent on its own also has a `kMessageType` number:
///
/// ```
/// struct LoadDocument {
///   static constexpr std::uint32_t kMessageType = 1;
///
///   std::uint64_t documentId = 0;
///   std::string_view source;
///
///   static constexpr auto Fields() {
///     return std::tuple{ipc::Field{"documentId", &LoadDocument::documentId},
///                       ipc::Field{"source", &LoadDocument::source, 16 * 1024 * 1024}};
///   }
/// };
/// ```
///
/// Encoding, decoding and limits all come from this one list. A variable-size field without a limit
/// is a compile error. So is leaving out a member of an ordinary struct, see
/// \ref details::kListsEveryMember for the exceptions.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include "donner/base/Expected.h"
#include "donner/base/Utils.h"
#include "donner/base/ipc/IpcError.h"

namespace donner::ipc {

template <typename T>
class List;

namespace details {

class Decoder;

template <typename T>
inline constexpr bool kIsList = false;
template <typename T>
inline constexpr bool kIsList<List<T>> = true;

/// True if \a T is one of \a Options.
template <typename T, typename... Options>
inline constexpr bool kIsAnyOf = (std::is_same_v<T, Options> || ...);

/// Types with the same width on every platform. `long` and `std::size_t` are not in the list; where
/// they are a different type from these, using one is a compile error.
template <typename T>
concept Scalar = kIsAnyOf<T, bool, std::uint8_t, std::uint16_t, std::uint32_t, std::uint64_t,
                          std::int8_t, std::int16_t, std::int32_t, std::int64_t, double>;

template <typename T>
concept UnsignedEnum = std::is_enum_v<T> && std::is_unsigned_v<std::underlying_type_t<T>>;

template <typename T>
concept ByteView = kIsAnyOf<T, std::string_view, std::span<const std::uint8_t>>;

template <typename T>
concept Message = std::is_aggregate_v<T> && requires { T::Fields(); };

/// Converts to any type, to count how many initializers an aggregate takes.
struct AnyInitializer {
  template <typename T>
  constexpr operator T() const noexcept;  // NOLINT: Implicit by design, never defined.
};

/// Converts only to a base class of \a Derived.
template <typename Derived>
struct BaseInitializer {
  template <typename T>
    requires(std::is_base_of_v<T, Derived> && !std::is_same_v<T, Derived>)
  constexpr operator T() const noexcept;  // NOLINT: Implicit by design, never defined.
};

/// True if the aggregate \a T has a base class, since those are initialized before all members.
template <typename T>
concept HasBaseClass = requires { T{BaseInitializer<T>{}}; };

template <typename T, std::size_t... Index>
consteval bool IsInitializableWith(std::index_sequence<Index...>) {
  return requires { T{(static_cast<void>(Index), AnyInitializer{})...}; };
}

/// Returns the number of members of the aggregate \a T.
template <typename T, std::size_t Count = 0>
consteval std::size_t AggregateMemberCount() {
  if constexpr (IsInitializableWith<T>(std::make_index_sequence<Count + 1>{})) {
    return AggregateMemberCount<T, Count + 1>();
  } else {
    return Count;
  }
}

/// Returns true if both fields describe the same member.
template <typename FieldA, typename FieldB>
constexpr bool IsSameMember(const FieldA& a, const FieldB& b) {
  if constexpr (std::is_same_v<FieldA, FieldB>) {
    return a.member == b.member;
  } else {
    return false;
  }
}

/// Returns true if `T::Fields()` lists no member twice.
template <Message T>
consteval bool ListsNoMemberTwice() {
  return std::apply(
      [](const auto&... field) {
        [[maybe_unused]] const auto timesListed = [&](const auto& candidate) {
          return (std::size_t{0} + ... + std::size_t{IsSameMember(candidate, field)});
        };
        return ((timesListed(field) == 1) && ...);
      },
      T::Fields());
}

template <typename Owner, typename FieldList>
inline constexpr bool kOwnsEveryField = false;
/// True if every field is a member of \a Owner itself, not of a base class.
template <typename Owner, typename... Fields>
inline constexpr bool kOwnsEveryField<Owner, std::tuple<Fields...>> =
    (std::is_same_v<typename Fields::OwnerType, Owner> && ...);

/// True if `T::Fields()` lists each member of \a T exactly once, and \a T has no base class.
///
/// The count of members ends early at a member that \ref AnyInitializer cannot initialize, such as
/// a reference. A type with a reference is not assignable, and one without members is empty.
///
/// This catches mistakes in ordinary message structs, but it is not complete. The count also ends
/// early at a member whose class has an unconstrained constructor template, a message with its own
/// `operator=` can hide a reference, and unions are not checked.
template <Message T>
inline constexpr bool kListsEveryMember =
    !HasBaseClass<T> && std::is_copy_assignable_v<T> &&
    AggregateMemberCount<T>() == std::tuple_size_v<decltype(T::Fields())> &&
    (std::tuple_size_v<decltype(T::Fields())> > 0 || std::is_empty_v<T>) &&
    kOwnsEveryField<T, decltype(T::Fields())> && ListsNoMemberTwice<T>();

}  // namespace details

/**
 * Describes one member of a message.
 *
 * @tparam Owner Message type.
 * @tparam T Type of the member: `bool`, a fixed-width integer, `double`, an enum with an unsigned
 *   underlying type, `std::string_view`, `std::span<const std::uint8_t>`, \ref List, or another
 *   message, which is stored inline.
 */
template <typename Owner, typename T>
struct Field {
  using OwnerType = Owner;  //!< Type of the message.
  using Value = T;          //!< Type of the member.

  std::string_view name;  //!< Name for error messages.
  T Owner::* member;      //!< Member that holds the value.
  /// Largest accepted size or count of a variable-size field, or numeric value of another field.
  std::uint64_t limit;

  /**
   * Describes a scalar or a nested message. Every value of a scalar's type is accepted.
   *
   * @param name Name for error messages.
   * @param member Member that holds the value.
   */
  consteval Field(const char* name, T Owner::* member)
    requires(details::Scalar<T> || details::Message<T>)
      : name(name),
        member(member),
        limit(std::is_same_v<T, bool> ? 1 : std::numeric_limits<std::uint64_t>::max()) {}

  /**
   * Describes a variable-size field.
   *
   * @param name Name for error messages.
   * @param member Member that holds the value.
   * @param maxCount Largest accepted number of bytes of a string or byte span, or of elements of a
   *   list.
   */
  consteval Field(const char* name, T Owner::* member, std::uint32_t maxCount)
    requires(details::ByteView<T> || details::kIsList<T>)
      : name(name), member(member), limit(maxCount) {}

  /**
   * Describes an enum. All values from zero to \p last are accepted, so the enum must have no gaps.
   *
   * @param name Name for error messages.
   * @param member Member that holds the value.
   * @param last Enumerator with the largest value.
   */
  consteval Field(const char* name, T Owner::* member, T last)
    requires details::UnsignedEnum<T>
      : name(name),
        member(member),
        limit(static_cast<std::uint64_t>(static_cast<std::underlying_type_t<T>>(last))) {}
};

/**
 * Read-only list of messages.
 *
 * A decoded list refers to the encoded elements in the caller's buffer, and \ref forEach decodes
 * them one at a time, so neither decoding nor reading a list allocates memory. To send a list, wrap
 * existing elements with \ref FromItems.
 *
 * @tparam T Element type, a message with at least one field. It may contain a `List` of itself.
 */
template <typename T>
class List {
public:
  /// Construct an empty list.
  List() = default;

  /**
   * Returns a list for encoding that refers to \p items, without copying them.
   *
   * @param items Elements, which must outlive the list.
   */
  static List FromItems(std::span<const T> items UTILS_LIFETIME_BOUND) {
    List result;
    result.items_ = items.data();
    result.size_ = items.size();
    return result;
  }

  /// Returns the number of elements.
  std::size_t size() const { return size_; }

  /// Returns true if there are no elements.
  bool empty() const { return size_ == 0; }

  /**
   * Calls \p visitor with each element in order.
   *
   * Strings, byte spans and lists inside an element still refer to the buffer that was decoded, so
   * they may be kept after \p visitor returns.
   *
   * A decoded list was already checked completely, so this fails only if the buffer has changed
   * since then. Every read is checked again, so such a change cannot cause an access outside the
   * buffer. The limits on depth and on the total number of elements are not checked again. A caller
   * that visits nested lists recursively relies on the depth limit, so if the buffer can change, it
   * needs its own.
   *
   * @param visitor Callable that takes a `const T&`.
   */
  template <typename Visitor>
  [[nodiscard]] Expected<void, IpcError> forEach(Visitor&& visitor) const;

private:
  friend class details::Decoder;

  List(std::span<const std::uint8_t> encoded, std::size_t size) : encoded_(encoded), size_(size) {}

  /// Elements to encode, or null for a decoded or empty list. A pointer, since `std::span` needs a
  /// complete type.
  const T* items_ = nullptr;
  std::span<const std::uint8_t> encoded_;  //!< Encoded elements of a decoded list.
  std::size_t size_ = 0;
};

namespace details {

template <Message T>
consteval std::uint64_t MinEncodedBytes();

/// Returns the encoded size of the smallest value of a field of type \a T.
template <typename T>
consteval std::uint64_t MinEncodedFieldBytes() {
  if constexpr (ByteView<T>) {
    return sizeof(std::uint32_t);
  } else if constexpr (kIsList<T>) {
    return 2 * sizeof(std::uint32_t);
  } else if constexpr (Message<T>) {
    return MinEncodedBytes<T>();
  } else {
    return sizeof(T);
  }
}

/// Returns the encoded size of the smallest message of type \a T.
template <Message T>
consteval std::uint64_t MinEncodedBytes() {
  return []<typename... Fields>(std::type_identity<std::tuple<Fields...>>) {
    return (std::uint64_t{0} + ... + MinEncodedFieldBytes<typename Fields::Value>());
  }(std::type_identity<decltype(T::Fields())>{});
}

}  // namespace details

}  // namespace donner::ipc
