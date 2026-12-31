#pragma once
/// @file
/// Inline-backed unsorted flat set reusing \ref donner::detail::SmallTypedVectorStorage.

#include <concepts>
#include <cstddef>
#include <functional>
#include <span>
#include <utility>

#include "donner/base/SmallFlatMap.h"
#include "donner/base/Utils.h"

namespace donner {

/**
 * Compact unsorted set with \p InlineCapacity inline entries and heap fallback via
 * \ref detail::GrowVectorBuffer / \ref detail::FreeVectorBuffer.
 *
 * @tparam Key Stored element type.
 * @tparam InlineCapacity Elements stored inline without heap allocation.
 * @tparam KeyEqual Equality predicate (transparent by default).
 */
template <typename Key, std::size_t InlineCapacity, typename KeyEqual = std::equal_to<>>
class SmallFlatSet {
public:
  using key_type = Key;
  using value_type = Key;
  using size_type = std::size_t;
  using iterator = const Key*;
  using const_iterator = const Key*;

  SmallFlatSet() noexcept = default;

  [[nodiscard]] bool empty() const noexcept { return storage_.empty(); }
  [[nodiscard]] size_type size() const noexcept { return storage_.size(); }
  [[nodiscard]] size_type capacity() const noexcept { return storage_.capacity(); }
  [[nodiscard]] bool isHeapAllocated() const noexcept { return storage_.isHeapAllocated(); }

  void reserve(size_type minCapacity) { storage_.reserve(minCapacity); }
  void clear() noexcept { storage_.clear(); }

  const_iterator begin() const noexcept UTILS_LIFETIME_BOUND { return storage_.begin(); }
  const_iterator cbegin() const noexcept UTILS_LIFETIME_BOUND { return storage_.begin(); }
  const_iterator end() const noexcept UTILS_LIFETIME_BOUND { return storage_.end(); }
  const_iterator cend() const noexcept UTILS_LIFETIME_BOUND { return storage_.end(); }

  [[nodiscard]] std::span<const Key> values() const noexcept UTILS_LIFETIME_BOUND {
    return {storage_.begin(), storage_.size()};
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  const_iterator find(const K& key) const noexcept UTILS_LIFETIME_BOUND {
    for (const_iterator it = begin(), finish = end(); it != finish; ++it) {
      if (keyEqual_(*it, key)) {
        return it;
      }
    }
    return end();
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  [[nodiscard]] bool contains(const K& key) const noexcept {
    return find(key) != end();
  }

  bool insert(const Key& value) {
    if (contains(value)) {
      return false;
    }
    storage_.emplaceBack(value);
    return true;
  }

  bool insert(Key&& value) {
    if (contains(value)) {
      return false;
    }
    storage_.emplaceBack(std::move(value));
    return true;
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  bool erase(const K& key) noexcept {
    for (Key *it = storage_.begin(), *finish = storage_.end(); it != finish; ++it) {
      if (keyEqual_(*it, key)) {
        storage_.eraseUnsorted(it);
        return true;
      }
    }
    return false;
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  bool eraseOrdered(const K& key) noexcept {
    for (Key *it = storage_.begin(), *finish = storage_.end(); it != finish; ++it) {
      if (keyEqual_(*it, key)) {
        storage_.eraseOrdered(it);
        return true;
      }
    }
    return false;
  }

  template <typename Pred>
  size_type eraseIf(Pred&& pred) {
    return storage_.eraseIf(std::forward<Pred>(pred));
  }

private:
  detail::SmallTypedVectorStorage<Key, InlineCapacity> storage_;
  [[no_unique_address]] KeyEqual keyEqual_{};
};

}  // namespace donner
