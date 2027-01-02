#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <new>
#include <ostream>
#include <type_traits>
#include <utility>

#include "donner/base/Utils.h"

namespace donner {

/**
 * A vector with small-size optimization.
 *
 * This vector can store a small number of elements on the stack. If the number of elements exceeds
 * the stack capacity, it will allocate memory on the heap. This can reduce memory allocations for
 * small vectors.
 *
 * @tparam T Type of elements stored in the vector.
 * @tparam DefaultSize Number of elements that can be stored on the stack.
 */
template <typename T, std::size_t DefaultSize>
class SmallVector {
public:
  using value_type = T;              //!< Type of elements stored in the vector.
  using size_type = std::size_t;     //!< Type used to represent the size of the vector.
  using reference = T&;              //!< Reference to an element in the vector.
  using const_reference = const T&;  //!< Const reference to an element in the vector.
  using iterator = T*;               //!< Iterator to an element in the vector.
  using const_iterator = const T*;   //!< Const iterator to an element in the vector.

  /**
   * Constructs an empty SmallVector.
   */
  SmallVector() noexcept : size_(0), capacity_(DefaultSize), isLong_(false) {}

  /**
   * Constructs a SmallVector with the elements from the initializer list.
   *
   * @param init Initializer list to initialize the elements of the vector.
   */
  SmallVector(std::initializer_list<T> init) : size_(0), capacity_(DefaultSize), isLong_(false) {
    ensureCapacity(init.size());

    for (const auto& value : init) {
      push_back(value);
    }
  }

  /**
   * Destructor for SmallVector.
   */
  ~SmallVector() {
    clear();
    if (isLong_) {
      deallocateHeap(data_.longData);
    }
  }

  /**
   * Copy constructor.
   *
   * @param other The SmallVector to copy from.
   */
  SmallVector(const SmallVector& other) : size_(0), capacity_(DefaultSize), isLong_(false) {
    ensureCapacity(other.size_);
    for (std::size_t i = 0; i < other.size_; ++i) {
      push_back(other[i]);
    }
  }

  /**
   * Copy assignment operator.
   *
   * @param other The SmallVector to copy from.
   * @return Reference to this SmallVector.
   */
  SmallVector& operator=(const SmallVector& other) {
    if (this != &other) {
      clear();
      ensureCapacity(other.size_);
      for (std::size_t i = 0; i < other.size_; ++i) {
        push_back(other[i]);
      }
    }
    return *this;
  }

  /**
   * Move constructor.
   *
   * @param other The SmallVector to move from.
   */
  SmallVector(SmallVector&& other) noexcept
      : size_(other.size_), capacity_(other.capacity_), isLong_(other.isLong_) {
    if (isLong_) {
      data_.longData = other.data_.longData;
      other.data_.longData = nullptr;
    } else {
      for (size_t i = 0; i < size_; ++i) {
        new (shortDataPtr(i)) T(std::move(*other.shortDataPtr(i)));
        if constexpr (!std::is_trivially_destructible_v<T>) {
          other.shortDataPtr(i)->~T();
        }
      }
    }
    other.size_ = 0;
    other.capacity_ = DefaultSize;
    other.isLong_ = false;
  }

  /**
   * Move assignment operator.
   *
   * @param other The SmallVector to move from.
   * @return Reference to this SmallVector.
   */
  SmallVector& operator=(SmallVector&& other) noexcept {
    if (this != &other) {
      clear();
      if (isLong_) {
        deallocateHeap(data_.longData);
      }

      size_ = other.size_;
      capacity_ = other.capacity_;
      isLong_ = other.isLong_;
      if (isLong_) {
        data_.longData = other.data_.longData;
        other.data_.longData = nullptr;
      } else {
        for (size_t i = 0; i < size_; ++i) {
          new (shortDataPtr(i)) T(std::move(*other.shortDataPtr(i)));
          if constexpr (!std::is_trivially_destructible_v<T>) {
            other.shortDataPtr(i)->~T();
          }
        }
      }
      other.size_ = 0;
      other.capacity_ = DefaultSize;
      other.isLong_ = false;
    }
    return *this;
  }

  /**
   * Adds an element to the end of the vector by copy.
   *
   * @param value The value to add.
   */
  void push_back(const T& value) { emplace_back(value); }

  /**
   * Adds an element to the end of the vector by move.
   *
   * @param value The value to move-add.
   */
  void push_back(T&& value) { emplace_back(std::move(value)); }

  /**
   * Ensures capacity for at least \p minCapacity elements without changing \ref size().
   *
   * @param minCapacity Minimum element capacity required.
   */
  void reserve(std::size_t minCapacity) { ensureCapacity(minCapacity); }

  /**
   * Constructs an element in-place at the end of the vector.
   *
   * @tparam Args Types of the arguments to forward to the constructor.
   * @param args Arguments to forward to the constructor of the element. They can refer to elements
   * of this vector.
   * @return Reference to the constructed element.
   */
  template <typename... Args>
  T& emplace_back(Args&&... args) {
    if (size_ < capacity_) {
      new (data() + size_) T(std::forward<Args>(args)...);
    } else {
      // INVARIANT: The new element is constructed while the old elements are still in place,
      // because an argument can refer to one of them.
      const std::size_t newCapacity = grownCapacity(size_ + 1);
      T* newData = allocateHeap(newCapacity);
      new (newData + size_) T(std::forward<Args>(args)...);
      moveToHeap(newData, newCapacity);
    }
    ++size_;
    return data()[size_ - 1];
  }

  /**
   * Removes the last element from the vector.
   */
  void pop_back() noexcept {
    if (size_ > 0) {
      --size_;
      if constexpr (!std::is_trivially_destructible_v<T>) {
        data()[size_].~T();
      }
    }
  }

  /**
   * Inserts an element at the specified position.
   *
   * @param pos Iterator to the position where the element will be inserted.
   * @param value The value to insert. It can be an element of this vector.
   * @return Iterator to the inserted element.
   */
  iterator insert(const_iterator pos, const T& value) { return insert(pos, T(value)); }

  /**
   * Moves an element into the specified position.
   *
   * @param pos Iterator to the position where the element will be inserted.
   * @param value The value to move from. It can be an element of this vector.
   * @return Iterator to the inserted element.
   */
  iterator insert(const_iterator pos, T&& value) {
    T movedValue(std::move(value));
    const size_t index = openGap(pos);
    new (data() + index) T(std::move(movedValue));
    ++size_;
    return begin() + index;
  }

  /**
   * Resizes the vector to contain \p newSize elements.
   *
   * If \p newSize is greater than the current size, new elements are default-constructed.
   * If \p newSize is less than the current size, elements are destroyed from the end.
   *
   * @param newSize The new size of the vector.
   */
  void resize(std::size_t newSize) {
    if (newSize > size_) {
      ensureCapacity(newSize);
      for (std::size_t i = size_; i < newSize; ++i) {
        new (data() + i) T();
      }
    } else if (newSize < size_) {
      if constexpr (!std::is_trivially_destructible_v<T>) {
        for (std::size_t i = newSize; i < size_; ++i) {
          data()[i].~T();
        }
      }
    }
    size_ = newSize;
  }

  /**
   * Replaces the contents of the vector with copies of elements from the range [first, last).
   *
   * @tparam InputIt An input iterator type.
   * @param first Iterator to the first element of the range.
   * @param last Iterator past the last element of the range.
   */
  template <typename InputIt>
  void assign(InputIt first, InputIt last) {
    clear();
    for (InputIt it = first; it != last; ++it) {
      push_back(*it);
    }
  }

  /**
   * Clears the contents of the vector.
   */
  void clear() noexcept {
    if constexpr (!std::is_trivially_destructible_v<T>) {
      for (std::size_t i = 0; i < size_; ++i) {
        data()[i].~T();
      }
    }
    size_ = 0;
  }

  /**
   * Gets the data stored in the vector.
   */
  T* data() noexcept UTILS_LIFETIME_BOUND { return isLong_ ? data_.longData : shortDataPtr(0); }

  /**
   * Gets the data stored in the vector (const version).
   */
  const T* data() const noexcept UTILS_LIFETIME_BOUND {
    return isLong_ ? data_.longData : shortDataPtr(0);
  }

  /**
   * Returns the number of elements in the vector.
   */
  std::size_t size() const noexcept { return size_; }

  /**
   * Returns the capacity of the vector.
   */
  std::size_t capacity() const noexcept { return capacity_; }

  /**
   * Checks if the vector is empty.
   *
   * @return True if the vector is empty, false otherwise.
   */
  bool empty() const noexcept { return size_ == 0; }

  /**
   * Accesses the element at the specified index.
   *
   * @param index Index of the element to access.
   * @return Reference to the element at the specified index.
   */
  T& operator[](std::size_t index) noexcept(false) UTILS_LIFETIME_BOUND {
    assert(index < size_ && "Index out of bounds");
    return data()[index];
  }

  /**
   * Accesses the element at the specified index (const version).
   *
   * @param index Index of the element to access.
   * @return Const reference to the element at the specified index.
   */
  const T& operator[](std::size_t index) const noexcept(false) UTILS_LIFETIME_BOUND {
    assert(index < size_ && "Index out of bounds");
    return data()[index];
  }

  /**
   * Returns a reference to the first element in the vector.
   *
   * @return Reference to the first element.
   */
  T& front() noexcept(false) UTILS_LIFETIME_BOUND {
    assert(size_ > 0 && "Cannot call front() on an empty vector");
    return data()[0];
  }

  /**
   * Returns a const reference to the first element in the vector.
   *
   * @return Const reference to the first element.
   */
  const T& front() const noexcept(false) UTILS_LIFETIME_BOUND {
    assert(size_ > 0 && "Cannot call front() on an empty vector");
    return data()[0];
  }

  /**
   * Returns a reference to the last element in the vector.
   *
   * @return Reference to the last element.
   */
  T& back() noexcept(false) UTILS_LIFETIME_BOUND {
    assert(size_ > 0 && "Cannot call back() on an empty vector");
    return data()[size_ - 1];
  }

  /**
   * Returns a const reference to the last element in the vector.
   *
   * @return Const reference to the last element.
   */
  const T& back() const noexcept(false) UTILS_LIFETIME_BOUND {
    assert(size_ > 0 && "Cannot call back() on an empty vector");
    return data()[size_ - 1];
  }

  /**
   * Returns an iterator to the beginning of the vector.
   */
  iterator begin() noexcept UTILS_LIFETIME_BOUND { return data(); }

  /**
   * Returns an iterator to the end of the vector.
   */
  iterator end() noexcept UTILS_LIFETIME_BOUND { return data() + size_; }

  /**
   * Returns a const iterator to the beginning of the vector.
   */
  const_iterator begin() const noexcept UTILS_LIFETIME_BOUND { return data(); }

  /**
   * Returns a const iterator to the end of the vector.
   */
  const_iterator end() const noexcept UTILS_LIFETIME_BOUND { return begin() + size_; }

  /// Ostream output operator for SmallVector.
  friend std::ostream& operator<<(std::ostream& os, const SmallVector<T, DefaultSize>& vec) {
    os << "[";

    for (std::size_t i = 0; i < vec.size(); ++i) {
      if (i > 0) {
        os << ", ";
      }
      os << vec[i];
    }

    os << "]";

    return os;
  }

private:
  /// Moves the elements from \p pos on back by one place, and returns the index of the free place.
  /// The caller must construct an element there and increase the size.
  std::size_t openGap(const_iterator pos) {
    const std::size_t index = std::min<std::size_t>(pos - begin(), size_);
    ensureCapacity(size_ + 1);
    for (std::size_t i = size_; i > index; --i) {
      new (data() + i) T(std::move(data()[i - 1]));
      if constexpr (!std::is_trivially_destructible_v<T>) {
        data()[i - 1].~T();
      }
    }
    return index;
  }

  T* shortDataPtr(std::size_t index) {
    return reinterpret_cast<T*>(data_.shortData.data + (index * sizeof(T)));
  }

  const T* shortDataPtr(std::size_t index) const {
    return reinterpret_cast<const T*>(data_.shortData.data + (index * sizeof(T)));
  }

  static T* allocateHeap(std::size_t count) {
    UTILS_RELEASE_ASSERT(count <= std::numeric_limits<std::size_t>::max() / sizeof(T));
    const std::size_t bytes = count * sizeof(T);
    if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
      return static_cast<T*>(::operator new(bytes, std::align_val_t{alignof(T)}));
    } else {
      return static_cast<T*>(::operator new(bytes));
    }
  }

  static void deallocateHeap(T* ptr) noexcept {
    if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
      ::operator delete(ptr, std::align_val_t{alignof(T)});
    } else {
      ::operator delete(ptr);
    }
  }

  /**
   * Ensures that the vector has enough capacity to store the specified number of elements.
   *
   * @param newCapacity The new capacity to ensure.
   */
  void ensureCapacity(std::size_t newCapacity) {
    if (newCapacity <= capacity_) {
      return;
    }

    const std::size_t newCapacityAdjusted = grownCapacity(newCapacity);
    moveToHeap(allocateHeap(newCapacityAdjusted), newCapacityAdjusted);
  }

  /// Returns the capacity to allocate when at least \p minCapacity elements are needed.
  std::size_t grownCapacity(std::size_t minCapacity) const {
    const std::size_t doubled =
        capacity_ <= std::numeric_limits<std::size_t>::max() / 2 ? capacity_ * 2 : minCapacity;
    return std::max(doubled, minCapacity);
  }

  /// Moves all elements to \p newData, which has room for \p newCapacity elements, and makes it the
  /// storage of this vector.
  void moveToHeap(T* newData, std::size_t newCapacity) {
    T* oldData = isLong_ ? data_.longData : shortDataPtr(0);
    for (std::size_t i = 0; i < size_; ++i) {
      new (newData + i) T(std::move(oldData[i]));

      if constexpr (!std::is_trivially_destructible_v<T>) {
        oldData[i].~T();
      }
    }

    if (isLong_) {
      deallocateHeap(data_.longData);
    }

    data_.longData = newData;
    isLong_ = true;
    capacity_ = newCapacity;
  }

  std::size_t size_;      //!< Number of elements in the vector.
  std::size_t capacity_;  //!< Capacity of the vector.
  bool isLong_;           //!< True if the vector is using the long data storage.

  /**
   * Union to store the data for the vector.
   */
  union Data {
    /// Inline buffer backing storage used while the vector fits within \p DefaultSize.
    struct ShortData {
      alignas(T) std::byte data[sizeof(T) * DefaultSize];  ///< Raw inline storage bytes.
    } shortData;                                           //!< Data storage for small vectors.
    T* longData;                                           //!< Data storage for large vectors.

    Data() : longData(nullptr) {}
    ~Data() {}

    Data(const Data&) = delete;
    Data& operator=(const Data&) = delete;
    Data(Data&&) = delete;
    Data& operator=(Data&&) = delete;
  };

  Data data_;  //!< Data storage for the vector.
};

}  // namespace donner
