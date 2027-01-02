#include "donner/engine/core/Rng.h"

#include <gtest/gtest.h>

#include <set>

namespace donner::engine {

TEST(RngTest, SameSeedSameSequence) {
  Rng a(1234);
  Rng b(1234);
  for (int i = 0; i < 1000; ++i) {
    EXPECT_EQ(a.nextU64(), b.nextU64());
  }
}

TEST(RngTest, KnownValuesAreStable) {
  // Pinned outputs, checked against an independent reference implementation of SplitMix64 and
  // xoshiro256**. Any change here breaks every recorded replay.
  Rng rng(0);
  EXPECT_EQ(rng.nextU64(), 0x99ec5f36cb75f2b4ULL);
  EXPECT_EQ(rng.nextU64(), 0xbf6e1f784956452aULL);
  Rng seeded(42);
  EXPECT_EQ(seeded.nextU64(), 0x15780b2e0c2ec716ULL);
}

TEST(RngTest, DifferentSeedsDiffer) {
  Rng a(1);
  Rng b(2);
  EXPECT_NE(a.nextU64(), b.nextU64());
}

TEST(RngTest, UnitIsInHalfOpenRange) {
  Rng rng(7);
  for (int i = 0; i < 10000; ++i) {
    const double v = rng.unit();
    EXPECT_GE(v, 0.0);
    EXPECT_LT(v, 1.0);
  }
}

TEST(RngTest, RangeIntCoversBothEndsAndNothingElse) {
  Rng rng(9);
  std::set<int64_t> seen;
  for (int i = 0; i < 1000; ++i) {
    const int64_t v = rng.rangeInt(-2, 2);
    EXPECT_GE(v, -2);
    EXPECT_LE(v, 2);
    seen.insert(v);
  }
  EXPECT_EQ(seen.size(), 5u);
  EXPECT_EQ(rng.rangeInt(5, 5), 5);
  EXPECT_EQ(rng.rangeInt(5, 1), 5);
  // The full 64-bit range must not overflow.
  (void)rng.rangeInt(INT64_MIN, INT64_MAX);
}

TEST(RngTest, BelowZeroAndOne) {
  Rng rng(3);
  EXPECT_EQ(rng.below(0), 0u);
  EXPECT_EQ(rng.below(1), 0u);
}

TEST(RngTest, ChanceClampsProbability) {
  Rng rng(5);
  for (int i = 0; i < 100; ++i) {
    EXPECT_FALSE(rng.chance(0.0));
    EXPECT_FALSE(rng.chance(-1.0));
    EXPECT_TRUE(rng.chance(1.0));
    EXPECT_TRUE(rng.chance(2.0));
  }
}

TEST(RngTest, RangeStaysInBounds) {
  Rng rng(11);
  for (int i = 0; i < 1000; ++i) {
    const double v = rng.range(-3.0, 5.0);
    EXPECT_GE(v, -3.0);
    EXPECT_LT(v, 5.0);
  }
}

TEST(RngTest, StateRoundTrips) {
  Rng rng(77);
  rng.nextU64();
  const Rng::State saved = rng.state();
  const uint64_t expected = rng.nextU64();
  Rng other(1);
  other.setState(saved);
  EXPECT_EQ(other.nextU64(), expected);

  Rng zero(5);
  zero.setState(Rng::State{});
  EXPECT_EQ(zero.state(), Rng(0).state());
}

TEST(RngTest, ForkIsIndependentAndDeterministic) {
  Rng a(100);
  Rng b(100);
  Rng forkA = a.fork(1);
  Rng forkB = b.fork(1);
  EXPECT_EQ(forkA.nextU64(), forkB.nextU64());
  EXPECT_EQ(a.nextU64(), b.nextU64());

  Rng c(100);
  Rng forkC = c.fork(2);
  Rng d(100);
  Rng forkD = d.fork(1);
  EXPECT_NE(forkC.nextU64(), forkD.nextU64());
}

}  // namespace donner::engine
