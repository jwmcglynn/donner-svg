#pragma once
/// @file
/// Seeded random numbers that produce the same sequence on every platform and compiler.

#include <array>
#include <cstdint>

namespace donner::engine {

/**
 * Deterministic pseudo-random number generator (xoshiro256**, seeded through SplitMix64).
 *
 * Every result is computed with integer arithmetic, or with a single IEEE-754 operation on an
 * exactly representable value, so the same seed yields bit-identical numbers on every platform.
 * Not suitable for cryptography.
 *
 * ```
 * Rng rng(42);
 * const int64_t damage = rng.rangeInt(3, 6);  // 3, 4, 5 or 6
 * const double spread = rng.range(-0.5, 0.5);
 * Rng cosmetic = rng.fork(1);  // Independent stream, gameplay numbers stay unchanged.
 * ```
 */
class Rng {
public:
  /// Complete generator state, for snapshots and replays.
  struct State {
    std::array<uint64_t, 4> words{};  //!< The four xoshiro256 state words.

    /// Equality operator.
    bool operator==(const State&) const = default;
  };

  /**
   * Seeds the generator. Every seed, including zero, gives a valid and distinct sequence.
   *
   * @param seed Seed value.
   */
  explicit Rng(uint64_t seed = 0);

  /// Returns the next raw 64-bit value.
  uint64_t nextU64();

  /// Returns the next raw 32-bit value (the high bits of \ref nextU64).
  uint32_t nextU32() { return static_cast<uint32_t>(nextU64() >> 32); }

  /**
   * Returns an unbiased integer in `[0, bound)`.
   *
   * @param bound Exclusive upper bound. Zero returns zero.
   */
  uint64_t below(uint64_t bound);

  /**
   * Returns an unbiased integer in `[lo, hi]`, both inclusive. Returns \p lo if `hi < lo`.
   *
   * @param lo Inclusive lower bound.
   * @param hi Inclusive upper bound.
   */
  int64_t rangeInt(int64_t lo, int64_t hi);

  /// Returns a double in `[0, 1)` with 53 random bits.
  double unit();

  /**
   * Returns a double in `[lo, hi)`.
   *
   * @param lo Lower bound.
   * @param hi Upper bound.
   */
  double range(double lo, double hi);

  /**
   * Returns true with the given probability.
   *
   * @param probability Probability in `[0, 1]`; values outside are clamped.
   */
  bool chance(double probability);

  /// Returns -1.0 or +1.0 with equal probability.
  double sign() { return (nextU64() >> 63) != 0 ? 1.0 : -1.0; }

  /**
   * Derives an independent generator, so that a second consumer (for example cosmetic effects)
   * never changes the numbers this generator produces afterwards beyond one draw.
   *
   * @param salt Distinguishes several streams forked at the same point.
   */
  Rng fork(uint64_t salt);

  /// Returns the complete state.
  const State& state() const { return state_; }

  /**
   * Restores a state previously returned by \ref state. An all-zero state is invalid for
   * xoshiro256 and is replaced by the state of seed zero.
   *
   * @param state State to restore.
   */
  void setState(const State& state);

private:
  State state_;
};

}  // namespace donner::engine
