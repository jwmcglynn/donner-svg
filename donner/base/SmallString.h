#pragma once
/// @file
/// Mutable small-string builder with inline storage, NUL termination, and heap fallback.
///
/// Complements \ref donner::RcString (immutable copy-on-write string with 31-byte SSO on 64-bit
/// targets): use `SmallString<N>` for short-lived formatting and concatenation (attributes, CSS
/// tokens, path serialization) to avoid repeated `std::string` heap allocations above
/// `std::string`'s SSO limit, then convert to \ref donner::RcString or borrow via
/// `std::string_view`.
///
/// Avoid placing large `SmallString<N>` instances on the stack inside recursive functions.
/// Uses no C++ exceptions and no `std::any`.

#include <algorithm>
#include <cassert>
#include <compare>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/RcString.h"
#include "donner/base/Utils.h"

namespace donner {

/**
 * Mutable, always NUL-terminated string with \p InlineCapacity bytes of inline storage before
 * spilling to the heap.
 *
 * @tparam InlineCapacity Maximum string length (excluding the trailing NUL terminator) stored
 *   inline without heap allocation.
 */
template <std::size_t InlineCapacity = 64>
class SmallString {
  static_assert(InlineCapacity >= 1, "SmallString InlineCapacity must be at least 1");
  static_assert(InlineCapacity < std::numeric_limits<std::size_t>::max(),
                "SmallString InlineCapacity must leave room for NUL terminator");

public:
  using value_type = char;
  using size_type = std::size_t;
  using iterator = char*;
  using const_iterator = const char*;

  /// Constructs an empty SmallString.
  SmallString() noexcept { inlineData_[0] = '\0'; }

  /// Constructs a SmallString initialized with \p sv.
  explicit SmallString(std::string_view sv) { append(sv); }

  /// Constructs a SmallString initialized from a NUL-terminated C string.
  explicit SmallString(const char* cstr) {
    if (cstr != nullptr) {
      append(std::string_view(cstr));
    }
  }

  /// Destructor.
  ~SmallString() noexcept {
    if (isHeap_) {
      ::operator delete(heapData_);
    }
  }

  /// Copy constructor.
  SmallString(const SmallString& other) { append(other.view()); }

  /// Copy assignment operator.
  SmallString& operator=(const SmallString& other) {
    if (this != &other) {
      assign(other.view());
    }
    return *this;
  }

  /// Move constructor.
  SmallString(SmallString&& other) noexcept
      : size_(other.size_), capacity_(other.capacity_), isHeap_(other.isHeap_) {
    if (isHeap_) {
      heapData_ = other.heapData_;
      other.heapData_ = nullptr;
    } else {
      std::memcpy(inlineData_, other.inlineData_, size_ + 1);
    }
    other.size_ = 0;
    other.capacity_ = InlineCapacity;
    other.isHeap_ = false;
    other.inlineData_[0] = '\0';
  }

  /// Move assignment operator.
  SmallString& operator=(SmallString&& other) noexcept {
    if (this != &other) {
      if (isHeap_) {
        ::operator delete(heapData_);
      }
      size_ = other.size_;
      capacity_ = other.capacity_;
      isHeap_ = other.isHeap_;
      if (isHeap_) {
        heapData_ = other.heapData_;
        other.heapData_ = nullptr;
      } else {
        std::memcpy(inlineData_, other.inlineData_, size_ + 1);
      }
      other.size_ = 0;
      other.capacity_ = InlineCapacity;
      other.isHeap_ = false;
      other.inlineData_[0] = '\0';
    }
    return *this;
  }

  /// Assigns \p sv as the string contents, safe even when \p sv aliases this string.
  SmallString& assign(std::string_view sv) {
    if (sv.empty()) {
      clear();
      return *this;
    }
    if (aliasesSelf(sv)) {
      SmallString copy(sv);
      *this = std::move(copy);
      return *this;
    }
    clear();
    append(sv);
    return *this;
  }

  /// Replaces contents with \p sv.
  SmallString& operator=(std::string_view sv) { return assign(sv); }

  /// Ensures capacity for at least \p minCapacity characters (excluding the NUL terminator).
  void reserve(std::size_t minCapacity) {
    if (minCapacity <= capacity_) {
      return;
    }
    const std::size_t grown =
        capacity_ <= std::numeric_limits<std::size_t>::max() / 2 ? capacity_ * 2 : minCapacity;
    const std::size_t newCapacity = std::max(grown, minCapacity);
    UTILS_RELEASE_ASSERT(newCapacity < std::numeric_limits<std::size_t>::max());

    char* newData = static_cast<char*>(::operator new(newCapacity + 1));
    std::memcpy(newData, data(), size_ + 1);
    if (isHeap_) {
      ::operator delete(heapData_);
    }
    heapData_ = newData;
    capacity_ = newCapacity;
    isHeap_ = true;
  }

  /// Appends \p ch to the end of the string.
  void push_back(char ch) {
    reserve(size_ + 1);
    char* buf = data();
    buf[size_] = ch;
    buf[++size_] = '\0';
  }

  /// Removes the last character if non-empty.
  void pop_back() noexcept {
    if (size_ > 0) {
      --size_;
      data()[size_] = '\0';
    }
  }

  /// Appends \p sv to the end of the string, handling self-aliasing safely.
  SmallString& append(std::string_view sv) {
    if (sv.empty()) {
      return *this;
    }
    if (aliasesSelf(sv)) {
      const std::size_t offset = static_cast<std::size_t>(sv.data() - data());
      const std::size_t count = sv.size();
      UTILS_RELEASE_ASSERT(count <= std::numeric_limits<std::size_t>::max() - size_);
      reserve(size_ + count);
      char* buf = data();
      std::memmove(buf + size_, buf + offset, count);
      size_ += count;
      buf[size_] = '\0';
      return *this;
    }
    UTILS_RELEASE_ASSERT(sv.size() <= std::numeric_limits<std::size_t>::max() - size_);
    reserve(size_ + sv.size());
    char* buf = data();
    std::memcpy(buf + size_, sv.data(), sv.size());
    size_ += sv.size();
    buf[size_] = '\0';
    return *this;
  }

  /// Appends \p count bytes from \p ptr.
  SmallString& append(const char* ptr, std::size_t count) {
    if (count == 0) {
      return *this;
    }
    return append(std::string_view(ptr, count));
  }

  /// Appends a single character \p ch.
  SmallString& operator+=(char ch) {
    push_back(ch);
    return *this;
  }

  /// Appends \p sv.
  SmallString& operator+=(std::string_view sv) { return append(sv); }

  /// Resizes the string to \p newSize, filling new bytes with \p fill.
  void resize(std::size_t newSize, char fill = '\0') {
    if (newSize > size_) {
      reserve(newSize);
      std::memset(data() + size_, static_cast<unsigned char>(fill), newSize - size_);
    }
    size_ = newSize;
    data()[size_] = '\0';
  }

  /// Clears contents while retaining any allocated heap buffer.
  void clear() noexcept {
    size_ = 0;
    data()[0] = '\0';
  }

  /// Returns a mutable pointer to the NUL-terminated buffer.
  [[nodiscard]] char* data() noexcept UTILS_LIFETIME_BOUND {
    return isHeap_ ? heapData_ : inlineData_;
  }
  /// Returns a const pointer to the NUL-terminated buffer.
  [[nodiscard]] const char* data() const noexcept UTILS_LIFETIME_BOUND {
    return isHeap_ ? heapData_ : inlineData_;
  }
  /// Returns a NUL-terminated C-string pointer.
  [[nodiscard]] const char* c_str() const noexcept UTILS_LIFETIME_BOUND { return data(); }
  /// Returns a non-owning view of this string.
  [[nodiscard]] std::string_view view() const noexcept UTILS_LIFETIME_BOUND {
    return std::string_view(data(), size_);
  }
  /// Implicitly converts to a non-owning `std::string_view`.
  /* implicit */ operator std::string_view() const noexcept UTILS_LIFETIME_BOUND { return view(); }

  /// Returns an owning \ref RcString containing a copy of this string.
  [[nodiscard]] RcString toRcString() const { return RcString(view()); }
  /// Returns an owning `std::string` containing a copy of this string.
  [[nodiscard]] std::string str() const { return std::string(data(), size_); }

  /// Character access by index (debug-checked).
  char& operator[](std::size_t index) noexcept UTILS_LIFETIME_BOUND {
    assert(index < size_ && "SmallString index out of bounds");
    return data()[index];
  }
  /// Const character access by index (debug-checked).
  const char& operator[](std::size_t index) const noexcept UTILS_LIFETIME_BOUND {
    assert(index < size_ && "SmallString index out of bounds");
    return data()[index];
  }

  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
  /// Returns true when the buffer has spilled from inline storage to the heap.
  [[nodiscard]] bool isHeapAllocated() const noexcept { return isHeap_; }

  iterator begin() noexcept UTILS_LIFETIME_BOUND { return data(); }
  iterator end() noexcept UTILS_LIFETIME_BOUND { return data() + size_; }
  const_iterator begin() const noexcept UTILS_LIFETIME_BOUND { return data(); }
  const_iterator end() const noexcept UTILS_LIFETIME_BOUND { return data() + size_; }

  friend auto operator<=>(const SmallString& lhs, std::string_view rhs) noexcept {
    return lhs.view() <=> rhs;
  }
  friend bool operator==(const SmallString& lhs, std::string_view rhs) noexcept {
    return lhs.view() == rhs;
  }
  friend auto operator<=>(const SmallString& lhs, const SmallString& rhs) noexcept {
    return lhs.view() <=> rhs.view();
  }
  friend bool operator==(const SmallString& lhs, const SmallString& rhs) noexcept {
    return lhs.view() == rhs.view();
  }
  friend std::ostream& operator<<(std::ostream& os, const SmallString& self) {
    return os << self.view();
  }

private:
  [[nodiscard]] bool aliasesSelf(std::string_view sv) const noexcept {
    const char* beginPtr = data();
    const char* endPtr = beginPtr + size_;
    const std::greater_equal<const char*> ge;
    const std::less_equal<const char*> le;
    return ge(sv.data(), beginPtr) && le(sv.data(), endPtr);
  }

  std::size_t size_ = 0;
  std::size_t capacity_ = InlineCapacity;
  bool isHeap_ = false;
  char* heapData_ = nullptr;
  char inlineData_[InlineCapacity + 1] = {};
};

}  // namespace donner
