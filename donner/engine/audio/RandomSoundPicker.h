#pragma once
/// @file
/// Deterministic random sound selection without consecutive repetition.

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <vector>

#include "donner/engine/audio/AudioTypes.h"

namespace donner::engine {

/**
 * Selects sound handles from a candidate list without repeating the immediately previous choice.
 *
 * Uses a deterministic Fisher-Yates shuffle bag backed by xoshiro256** (seeded via SplitMix64),
 * ensuring every sound in the list is played once per cycle and preventing boundary repetition
 * when the bag reshuffles whenever at least two sounds are present.
 */
class RandomSoundPicker {
public:
  /**
   * Constructs a picker with an initial candidate list and PRNG seed.
   *
   * @param sounds Candidate sound handles.
   * @param seed Deterministic PRNG seed.
   */
  explicit RandomSoundPicker(std::span<const SoundId> sounds = {}, uint64_t seed = 1);

  /**
   * Constructs a picker from an initializer list of candidate handles and a PRNG seed.
   *
   * @param sounds Candidate sound handles.
   * @param seed Deterministic PRNG seed.
   */
  RandomSoundPicker(std::initializer_list<SoundId> sounds, uint64_t seed = 1);

  /**
   * Replaces the candidate list and reshuffles the bag.
   *
   * @param sounds New candidate sound handles.
   */
  void setSounds(std::span<const SoundId> sounds);

  /// Returns the current candidate list.
  const std::vector<SoundId>& sounds() const { return sounds_; }

  /// Returns true if the candidate list is empty.
  bool empty() const { return sounds_.empty(); }

  /// Returns the number of candidate sounds.
  size_t size() const { return sounds_.size(); }

  /**
   * Resets the PRNG and shuffle bag to a deterministic initial state.
   *
   * @param seed New deterministic seed.
   */
  void reset(uint64_t seed);

  /// Picks the next \ref SoundId without back-to-back repetition (or Invalid if empty).
  SoundId pick();

  /// Picks the next candidate index without back-to-back repetition (or `std::nullopt` if empty).
  std::optional<size_t> pickIndex();

private:
  uint64_t nextU64();
  size_t nextBelow(size_t bound);
  void refillBag();

  std::array<uint64_t, 4> state_{};
  std::vector<SoundId> sounds_;
  std::vector<size_t> bag_;
  size_t cursor_ = 0;
  std::optional<size_t> lastIndex_;
};

}  // namespace donner::engine
