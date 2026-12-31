#pragma once
/// @file
/// Inline-backed unsorted flat associative map reusing \ref donner::detail::GrowVectorBuffer and
/// \ref donner::detail::FreeVectorBuffer to keep template codegen small.
///
/// Zero heap allocation while `size() <= InlineCapacity`. Uses no C++ exceptions and no
/// `std::any`. Avoid placing large inline-buffered instances on the stack inside recursive
/// functions.

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

#include "donner/base/Utils.h"
#include "donner/base/VectorMap.h"

namespace donner {

namespace detail {

/**
 * Contiguous storage with \p InlineCapacity inline slots that spills to
 * \ref GrowVectorBuffer / \ref FreeVectorBuffer when capacity is exceeded.
 *
 * @tparam T Stored element type.
 * @tparam InlineCapacity Elements stored inline before allocating on the heap.
 */
template <typename T, std::size_t InlineCapacity>
class SmallTypedVectorStorage {
  static_assert(InlineCapacity >= 1, "InlineCapacity must be at least 1");

public:
  SmallTypedVectorStorage() noexcept = default;

  ~SmallTypedVectorStorage() noexcept {
    if (isHeap_) {
      FreeVectorBuffer(heapData_, size_, capacity_, alignof(T), kDestroyFn);
    } else {
      clear();
    }
  }

  SmallTypedVectorStorage(const SmallTypedVectorStorage& other)
    requires std::is_copy_constructible_v<T>
  {
    if (other.size_ > 0) {
      reserve(other.size_);
      std::uninitialized_copy_n(other.begin(), other.size_,
                                isHeap_ ? static_cast<T*>(heapData_) : inlineRawPtr());
      size_ = other.size_;
    }
  }

  SmallTypedVectorStorage& operator=(const SmallTypedVectorStorage& other)
    requires std::is_copy_constructible_v<T>
  {
    if (this == &other) {
      return *this;
    }
    clear();
    if (other.size_ > 0) {
      reserve(other.size_);
      std::uninitialized_copy_n(other.begin(), other.size_,
                                isHeap_ ? static_cast<T*>(heapData_) : inlineRawPtr());
      size_ = other.size_;
    }
    return *this;
  }

  SmallTypedVectorStorage(SmallTypedVectorStorage&& other) noexcept { moveFrom(other); }

  SmallTypedVectorStorage& operator=(SmallTypedVectorStorage&& other) noexcept {
    if (this != &other) {
      if (isHeap_) {
        FreeVectorBuffer(heapData_, size_, capacity_, alignof(T), kDestroyFn);
        isHeap_ = false;
        capacity_ = InlineCapacity;
      } else {
        clear();
      }
      moveFrom(other);
    }
    return *this;
  }

  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  [[nodiscard]] bool isHeapAllocated() const noexcept { return isHeap_; }

  T* begin() noexcept UTILS_LIFETIME_BOUND {
    if (isHeap_) {
      return static_cast<T*>(heapData_);
    }
    return size_ > 0 ? inlinePtr() : inlineRawPtr();
  }
  const T* begin() const noexcept UTILS_LIFETIME_BOUND {
    if (isHeap_) {
      return static_cast<const T*>(heapData_);
    }
    return size_ > 0 ? inlinePtr() : inlineRawPtr();
  }
  T* end() noexcept UTILS_LIFETIME_BOUND { return begin() + size_; }
  const T* end() const noexcept UTILS_LIFETIME_BOUND { return begin() + size_; }

  T& back() noexcept UTILS_LIFETIME_BOUND { return *(end() - 1); }
  const T& back() const noexcept UTILS_LIFETIME_BOUND { return *(end() - 1); }

  void reserve(std::size_t minCapacity) {
    if (minCapacity <= capacity_) {
      return;
    }
    if (isHeap_) {
      GrowVectorBuffer(heapData_, size_, capacity_, minCapacity, sizeof(T), alignof(T),
                       kRelocateFn);
      return;
    }

    // INVARIANT: Pass size=0 so GrowVectorBuffer allocates an uninitialized heap buffer before
    // moving inline elements out of inlineStorage_.
    void* newHeap = nullptr;
    std::size_t newCapacity = 0;
    const std::size_t target = minCapacity > InlineCapacity * 2 ? minCapacity : InlineCapacity * 2;
    GrowVectorBuffer(newHeap, 0, newCapacity, target, sizeof(T), alignof(T), kRelocateFn);

    if (size_ > 0) {
      T* src = inlinePtr();
      if constexpr (std::is_trivially_copyable_v<T>) {
        std::memcpy(newHeap, src, size_ * sizeof(T));
      } else {
        std::uninitialized_move_n(src, size_, static_cast<T*>(newHeap));
        if constexpr (!std::is_trivially_destructible_v<T>) {
          std::destroy_n(src, size_);
        }
      }
    }
    heapData_ = newHeap;
    capacity_ = newCapacity;
    isHeap_ = true;
  }

  template <typename... Args>
  T& emplaceBack(Args&&... args) UTILS_LIFETIME_BOUND {
    if (UTILS_PREDICT_FALSE(size_ == capacity_)) {
      reserve(size_ + 1);
    }
    T* slot = (isHeap_ ? static_cast<T*>(heapData_) : inlineRawPtr()) + size_;
    std::construct_at(slot, std::forward<Args>(args)...);
    ++size_;
    return *slot;
  }

  void popBack() noexcept {
    assert(size_ > 0 && "SmallTypedVectorStorage::popBack on empty storage");
    --size_;
    if constexpr (!std::is_trivially_destructible_v<T>) {
      std::destroy_at(end());
    }
  }

  void clear() noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
      std::destroy_n(begin(), size_);
    }
    size_ = 0;
  }

  T* eraseUnsorted(T* pos) noexcept UTILS_LIFETIME_BOUND {
    T* last = end() - 1;
    if (pos != last) {
      *pos = std::move(*last);
    }
    popBack();
    return pos;
  }

  T* eraseOrdered(T* pos) noexcept UTILS_LIFETIME_BOUND {
    T* last = end();
    for (T* it = pos + 1; it != last; ++it) {
      *(it - 1) = std::move(*it);
    }
    popBack();
    return pos;
  }

  template <typename Pred>
  std::size_t eraseIf(Pred&& pred) {
    T* write = begin();
    T* const finish = end();
    for (T* read = write; read != finish; ++read) {
      if (!pred(*read)) {
        if (write != read) {
          *write = std::move(*read);
        }
        ++write;
      }
    }
    const std::size_t removed = static_cast<std::size_t>(finish - write);
    if constexpr (!std::is_trivially_destructible_v<T>) {
      std::destroy(write, finish);
    }
    size_ -= removed;
    return removed;
  }

private:
  T* inlineRawPtr() noexcept { return reinterpret_cast<T*>(inlineStorage_); }
  const T* inlineRawPtr() const noexcept { return reinterpret_cast<const T*>(inlineStorage_); }
  // INVARIANT: Only call when size_ > 0 so inlineStorage_ holds live T objects (C++20
  // [ptr.launder]/2).
  T* inlinePtr() noexcept { return std::launder(inlineRawPtr()); }
  const T* inlinePtr() const noexcept { return std::launder(inlineRawPtr()); }

  void moveFrom(SmallTypedVectorStorage& other) noexcept {
    if (other.isHeap_) {
      heapData_ = std::exchange(other.heapData_, nullptr);
      size_ = std::exchange(other.size_, 0);
      capacity_ = std::exchange(other.capacity_, InlineCapacity);
      isHeap_ = true;
      other.isHeap_ = false;
      return;
    }

    if (other.size_ > 0) {
      if constexpr (std::is_trivially_copyable_v<T>) {
        std::memcpy(inlineRawPtr(), other.inlinePtr(), other.size_ * sizeof(T));
      } else {
        std::uninitialized_move_n(other.inlinePtr(), other.size_, inlineRawPtr());
        if constexpr (!std::is_trivially_destructible_v<T>) {
          std::destroy_n(other.inlinePtr(), other.size_);
        }
      }
    }
    size_ = std::exchange(other.size_, 0);
    capacity_ = InlineCapacity;
    isHeap_ = false;
  }

  static constexpr VectorRelocateFn kRelocateFn =
      std::is_trivially_copyable_v<T> ? nullptr : &RelocateVectorElements<T>;
  static constexpr VectorDestroyFn kDestroyFn =
      std::is_trivially_destructible_v<T> ? nullptr : &DestroyVectorElements<T>;

  void* heapData_ = nullptr;
  std::size_t size_ = 0;
  std::size_t capacity_ = InlineCapacity;
  bool isHeap_ = false;
  alignas(T) std::byte inlineStorage_[sizeof(T) * InlineCapacity];
};

}  // namespace detail

/**
 * Compact unsorted associative map with \p InlineCapacity inline entries and heap fallback via
 * \ref detail::GrowVectorBuffer / \ref detail::FreeVectorBuffer.
 *
 * @tparam Key Key type stored in each entry.
 * @tparam Mapped Mapped value type stored in each entry.
 * @tparam InlineCapacity Entries stored inline without heap allocation.
 * @tparam KeyEqual Equality predicate (transparent by default).
 */
template <typename Key, typename Mapped, std::size_t InlineCapacity,
          typename KeyEqual = std::equal_to<>>
class SmallFlatMap {
public:
  using key_type = Key;
  using mapped_type = Mapped;
  using value_type = std::pair<Key, Mapped>;
  using size_type = std::size_t;
  using iterator = value_type*;
  using const_iterator = const value_type*;

  SmallFlatMap() noexcept = default;

  [[nodiscard]] bool empty() const noexcept { return storage_.empty(); }
  [[nodiscard]] size_type size() const noexcept { return storage_.size(); }
  [[nodiscard]] size_type capacity() const noexcept { return storage_.capacity(); }
  [[nodiscard]] bool isHeapAllocated() const noexcept { return storage_.isHeapAllocated(); }

  void reserve(size_type minCapacity) { storage_.reserve(minCapacity); }
  void clear() noexcept { storage_.clear(); }

  iterator begin() noexcept UTILS_LIFETIME_BOUND { return storage_.begin(); }
  const_iterator begin() const noexcept UTILS_LIFETIME_BOUND { return storage_.begin(); }
  const_iterator cbegin() const noexcept UTILS_LIFETIME_BOUND { return storage_.begin(); }
  iterator end() noexcept UTILS_LIFETIME_BOUND { return storage_.end(); }
  const_iterator end() const noexcept UTILS_LIFETIME_BOUND { return storage_.end(); }
  const_iterator cend() const noexcept UTILS_LIFETIME_BOUND { return storage_.end(); }

  [[nodiscard]] std::span<const value_type> entries() const noexcept UTILS_LIFETIME_BOUND {
    return {storage_.begin(), storage_.size()};
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  iterator find(const K& key) noexcept UTILS_LIFETIME_BOUND {
    for (iterator it = begin(), finish = end(); it != finish; ++it) {
      if (keyEqual_(it->first, key)) {
        return it;
      }
    }
    return end();
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  const_iterator find(const K& key) const noexcept UTILS_LIFETIME_BOUND {
    for (const_iterator it = begin(), finish = end(); it != finish; ++it) {
      if (keyEqual_(it->first, key)) {
        return it;
      }
    }
    return end();
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  Mapped* findValue(const K& key) noexcept UTILS_LIFETIME_BOUND {
    const iterator it = find(key);
    return it != end() ? &it->second : nullptr;
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  const Mapped* findValue(const K& key) const noexcept UTILS_LIFETIME_BOUND {
    const const_iterator it = find(key);
    return it != end() ? &it->second : nullptr;
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  [[nodiscard]] bool contains(const K& key) const noexcept {
    return find(key) != end();
  }

  template <typename K>
    requires std::is_copy_constructible_v<Mapped> &&
             requires(const KeyEqual& eq, const Key& a, const K& b) {
               { eq(a, b) } -> std::convertible_to<bool>;
             }
  [[nodiscard]] Mapped valueOr(const K& key, const Mapped& fallback = Mapped{}) const {
    const const_iterator it = find(key);
    return it != end() ? it->second : fallback;
  }

  Mapped& operator[](const Key& key) UTILS_LIFETIME_BOUND { return tryEmplace(key).first->second; }
  Mapped& operator[](Key&& key) UTILS_LIFETIME_BOUND {
    return tryEmplace(std::move(key)).first->second;
  }

  template <typename... Args>
  std::pair<iterator, bool> tryEmplace(const Key& key, Args&&... args) UTILS_LIFETIME_BOUND {
    if (const iterator it = find(key); it != end()) {
      return {it, false};
    }
    value_type& inserted =
        storage_.emplaceBack(std::piecewise_construct, std::forward_as_tuple(key),
                             std::forward_as_tuple(std::forward<Args>(args)...));
    return {&inserted, true};
  }

  template <typename... Args>
  std::pair<iterator, bool> tryEmplace(Key&& key, Args&&... args) UTILS_LIFETIME_BOUND {
    if (const iterator it = find(key); it != end()) {
      return {it, false};
    }
    value_type& inserted =
        storage_.emplaceBack(std::piecewise_construct, std::forward_as_tuple(std::move(key)),
                             std::forward_as_tuple(std::forward<Args>(args)...));
    return {&inserted, true};
  }

  template <typename M>
  std::pair<iterator, bool> insertOrAssign(const Key& key, M&& value) UTILS_LIFETIME_BOUND {
    if (const iterator it = find(key); it != end()) {
      it->second = std::forward<M>(value);
      return {it, false};
    }
    value_type& inserted = storage_.emplaceBack(key, std::forward<M>(value));
    return {&inserted, true};
  }

  template <typename M>
  std::pair<iterator, bool> insertOrAssign(Key&& key, M&& value) UTILS_LIFETIME_BOUND {
    if (const iterator it = find(key); it != end()) {
      it->second = std::forward<M>(value);
      return {it, false};
    }
    value_type& inserted = storage_.emplaceBack(std::move(key), std::forward<M>(value));
    return {&inserted, true};
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  bool erase(const K& key) noexcept {
    const iterator it = find(key);
    if (it == end()) {
      return false;
    }
    storage_.eraseUnsorted(it);
    return true;
  }

  template <typename K>
    requires requires(const KeyEqual& eq, const Key& a, const K& b) {
      { eq(a, b) } -> std::convertible_to<bool>;
    }
  bool eraseOrdered(const K& key) noexcept {
    const iterator it = find(key);
    if (it == end()) {
      return false;
    }
    storage_.eraseOrdered(it);
    return true;
  }

  template <typename Pred>
  size_type eraseIf(Pred&& pred) {
    return storage_.eraseIf(std::forward<Pred>(pred));
  }

private:
  detail::SmallTypedVectorStorage<value_type, InlineCapacity> storage_;
  [[no_unique_address]] KeyEqual keyEqual_{};
};

}  // namespace donner
