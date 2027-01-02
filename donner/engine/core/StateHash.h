#pragma once
/// @file
/// A stable 64-bit hash for comparing simulation states across runs and platforms.

#include <bit>
#include <cstdint>
#include <string_view>

namespace donner::engine {

/**
 * Accumulates a 64-bit FNV-1a hash of values in a platform-independent byte order.
 *
 * Integers are hashed as little-endian bytes and doubles by their IEEE-754 bit pattern, with
 * `-0.0` folded into `0.0`, so equal states give equal hashes on every platform.
 */
class StateHasher {
public:
  /// Adds an unsigned integer.
  void add(uint64_t value) {
    for (int i = 0; i < 8; ++i) {
      addByte(static_cast<uint8_t>(value >> (8 * i)));
    }
  }

  /// Adds a signed integer.
  void addSigned(int64_t value) { add(static_cast<uint64_t>(value)); }

  /// Adds a boolean.
  void addBool(bool value) { addByte(value ? 1 : 0); }

  /// Adds a double by its bit pattern.
  void addDouble(double value) { add(std::bit_cast<uint64_t>(value == 0.0 ? 0.0 : value)); }

  /// Adds a string, prefixed by its length so that ("ab", "c") and ("a", "bc") differ.
  void addString(std::string_view value) {
    add(value.size());
    for (const char c : value) {
      addByte(static_cast<uint8_t>(c));
    }
  }

  /// The hash of everything added so far.
  uint64_t value() const { return hash_; }

private:
  void addByte(uint8_t byte) {
    hash_ ^= byte;
    hash_ *= 0x100000001b3ULL;
  }

  uint64_t hash_ = 0xcbf29ce484222325ULL;
};

}  // namespace donner::engine
