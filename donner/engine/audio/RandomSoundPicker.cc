#include "donner/engine/audio/RandomSoundPicker.h"

#include <utility>

namespace donner::engine {

namespace {

uint64_t SplitMix64(uint64_t& state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

uint64_t Rotl64(uint64_t x, int k) {
  return (x << k) | (x >> (64 - k));
}

}  // namespace

RandomSoundPicker::RandomSoundPicker(std::span<const SoundId> sounds, uint64_t seed) {
  reset(seed);
  setSounds(sounds);
}

RandomSoundPicker::RandomSoundPicker(std::initializer_list<SoundId> sounds, uint64_t seed)
    : RandomSoundPicker(std::span<const SoundId>(sounds.begin(), sounds.size()), seed) {}

void RandomSoundPicker::setSounds(std::span<const SoundId> sounds) {
  sounds_.assign(sounds.begin(), sounds.end());
  bag_.clear();
  cursor_ = 0;
  lastIndex_.reset();
}

void RandomSoundPicker::reset(uint64_t seed) {
  uint64_t split = seed;
  for (uint64_t& word : state_) {
    word = SplitMix64(split);
  }
  bag_.clear();
  cursor_ = 0;
  lastIndex_.reset();
}

SoundId RandomSoundPicker::pick() {
  const std::optional<size_t> index = pickIndex();
  if (!index.has_value()) {
    return SoundId::Invalid();
  }
  return sounds_[*index];
}

std::optional<size_t> RandomSoundPicker::pickIndex() {
  if (sounds_.empty()) {
    return std::nullopt;
  }
  if (sounds_.size() == 1) {
    lastIndex_ = 0;
    return 0;
  }
  if (cursor_ >= bag_.size()) {
    refillBag();
  }
  const size_t chosen = bag_[cursor_++];
  lastIndex_ = chosen;
  return chosen;
}

uint64_t RandomSoundPicker::nextU64() {
  const uint64_t result = Rotl64(state_[1] * 5, 7) * 9;
  const uint64_t t = state_[1] << 17;

  state_[2] ^= state_[0];
  state_[3] ^= state_[1];
  state_[1] ^= state_[2];
  state_[0] ^= state_[3];

  state_[2] ^= t;
  state_[3] = Rotl64(state_[3], 45);
  return result;
}

size_t RandomSoundPicker::nextBelow(size_t bound) {
  if (bound <= 1) {
    return 0;
  }
  const uint64_t bound64 = static_cast<uint64_t>(bound);
  const uint64_t threshold = (0ULL - bound64) % bound64;
  while (true) {
    const uint64_t value = nextU64();
    if (value >= threshold) {
      return static_cast<size_t>(value % bound64);
    }
  }
}

void RandomSoundPicker::refillBag() {
  bag_.resize(sounds_.size());
  for (size_t i = 0; i < sounds_.size(); ++i) {
    bag_[i] = i;
  }
  for (size_t i = bag_.size() - 1; i > 0; --i) {
    const size_t j = nextBelow(i + 1);
    std::swap(bag_[i], bag_[j]);
  }
  // INVARIANT: Prevent back-to-back repeats across shuffle-bag boundaries when >= 2 sounds exist.
  if (lastIndex_.has_value() && bag_[0] == *lastIndex_) {
    const size_t swapIndex = 1 + nextBelow(bag_.size() - 1);
    std::swap(bag_[0], bag_[swapIndex]);
  }
  cursor_ = 0;
}

}  // namespace donner::engine
