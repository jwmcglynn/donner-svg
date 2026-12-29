#pragma once
/// @file

#include <iterator>
#include <utility>
#include <vector>

namespace donner {

/**
 * Release memory of a vector if at most a quarter of it is in use, and all of it if the vector is
 * empty. Call this after removing elements from a vector that can stay small for a long time.
 *
 * Calling it after each removal takes constant time on average, because the vector keeps room to
 * grow to twice its size. Moves the elements, so iterators and references to them become invalid.
 *
 * @param values The vector.
 */
template <typename T>
void ReleaseSpareCapacity(std::vector<T>& values) {
  if (values.size() > values.capacity() / 4) {
    return;
  }
  std::vector<T> smaller;
  smaller.reserve(2 * values.size());
  smaller.assign(std::make_move_iterator(values.begin()), std::make_move_iterator(values.end()));
  values = std::move(smaller);
}

}  // namespace donner
