#include "donner/engine/core/Rng.h"

namespace donner::engine {
namespace {

uint64_t SplitMix64(uint64_t& state) {
  uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

constexpr uint64_t RotateLeft(uint64_t value, int bits) {
  return (value << bits) | (value >> (64 - bits));
}

Rng::State SeedState(uint64_t seed) {
  Rng::State state;
  for (uint64_t& word : state.words) {
    word = SplitMix64(seed);
  }
  return state;
}

}  // namespace

Rng::Rng(uint64_t seed) : state_(SeedState(seed)) {}

uint64_t Rng::nextU64() {
  std::array<uint64_t, 4>& s = state_.words;
  const uint64_t result = RotateLeft(s[1] * 5, 7) * 9;
  const uint64_t t = s[1] << 17;
  s[2] ^= s[0];
  s[3] ^= s[1];
  s[1] ^= s[2];
  s[0] ^= s[3];
  s[2] ^= t;
  s[3] = RotateLeft(s[3], 45);
  return result;
}

uint64_t Rng::below(uint64_t bound) {
  if (bound == 0) {
    return 0;
  }
  // Rejection sampling: draws in the final partial block of size `2^64 mod bound` are redrawn.
  const uint64_t threshold = (0 - bound) % bound;
  while (true) {
    const uint64_t draw = nextU64();
    if (draw >= threshold) {
      return draw % bound;
    }
  }
}

int64_t Rng::rangeInt(int64_t lo, int64_t hi) {
  if (hi <= lo) {
    return lo;
  }
  const uint64_t span = static_cast<uint64_t>(hi) - static_cast<uint64_t>(lo);
  const uint64_t offset = span == UINT64_MAX ? nextU64() : below(span + 1);
  return static_cast<int64_t>(static_cast<uint64_t>(lo) + offset);
}

double Rng::unit() {
  return static_cast<double>(nextU64() >> 11) * 0x1.0p-53;
}

double Rng::range(double lo, double hi) {
  // Separate statements so no compiler fuses them into one multiply-add.
  const double width = hi - lo;
  const double scaled = width * unit();
  return lo + scaled;
}

bool Rng::chance(double probability) {
  if (!(probability > 0.0)) {
    return false;
  }
  if (probability >= 1.0) {
    return true;
  }
  return unit() < probability;
}

Rng Rng::fork(uint64_t salt) {
  return Rng(nextU64() ^ (salt * 0xd1b54a32d192ed03ULL));
}

void Rng::setState(const State& state) {
  if (state.words[0] == 0 && state.words[1] == 0 && state.words[2] == 0 && state.words[3] == 0) {
    state_ = SeedState(0);
  } else {
    state_ = state;
  }
}

}  // namespace donner::engine
