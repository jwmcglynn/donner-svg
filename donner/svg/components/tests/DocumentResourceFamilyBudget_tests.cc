#include "donner/svg/components/DocumentResourceFamilyBudget.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <barrier>
#include <cstddef>
#include <limits>
#include <memory>
#include <thread>

namespace donner::svg::components {
namespace {

using testing::ElementsAre;
using testing::IsFalse;
using testing::IsTrue;

DocumentResourceFamilyBudget::Limits MakeLimits(std::size_t perKindBytes, std::size_t totalBytes) {
  return DocumentResourceFamilyBudget::Limits{
      .parsedPayloadBytes = perKindBytes,
      .geometryBytes = perKindBytes,
      .computedFilterBytes = perKindBytes,
      .computedStyleBytes = perKindBytes,
      .maximumTotalRetainedBytes = totalBytes,
      .decodedImageBytes = perKindBytes,
  };
}

TEST(DocumentResourceFamilyBudgetTest, DefaultPreservesTwoFullCategoryReservations) {
  DocumentResourceFamilyBudget budget;

  EXPECT_EQ(budget.limits().maximumTotalRetainedBytes,
            DocumentResourceFamilyBudget::kDefaultMaximumTotalRetainedBytes);
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, 64 * 1024 * 1024),
              IsTrue());
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 64 * 1024 * 1024),
              IsTrue());
  EXPECT_EQ(budget.totalRetainedBytes(), 128 * 1024 * 1024);
}

TEST(DocumentResourceFamilyBudgetTest, EnforcesAggregateBoundaryAcrossAllKinds) {
  DocumentResourceFamilyBudget budget(MakeLimits(64, 95));

  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, 19), IsTrue());
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 19), IsTrue());
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ComputedFilter, 19), IsTrue());
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ComputedStyle, 19), IsTrue());
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::DecodedImage, 19), IsTrue());
  EXPECT_EQ(budget.totalRetainedBytes(), 95u);

  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, 1), IsFalse());
  EXPECT_THAT(budget.securityStats().retainedBytes, ElementsAre(19, 19, 19, 19, 19));
  EXPECT_EQ(budget.totalRetainedBytes(), 95u);
  EXPECT_EQ(budget.securityStats().rejectedReservations, 1u);
  EXPECT_THAT(budget.securityStats().rejected, IsTrue());
}

TEST(DocumentResourceFamilyBudgetTest, AvailableBytesHonorsKindTotalAndRejectionLimits) {
  using Kind = DocumentResourceFamilyBudget::Kind;
  DocumentResourceFamilyBudget budget(MakeLimits(64, 76));
  EXPECT_EQ(budget.availableBytes(Kind::DecodedImage), 64u);
  ASSERT_TRUE(budget.reserve(Kind::Geometry, 20));
  EXPECT_EQ(budget.availableBytes(Kind::DecodedImage), 56u);
  ASSERT_TRUE(budget.reserve(Kind::DecodedImage, 19));
  EXPECT_EQ(budget.availableBytes(Kind::DecodedImage), 37u);
  budget.release(Kind::Geometry, 10);
  EXPECT_EQ(budget.availableBytes(Kind::DecodedImage), 45u);
  EXPECT_EQ(budget.availableBytes(Kind::Count), 0u);
  EXPECT_FALSE(budget.reserve(Kind::DecodedImage, 46));
  EXPECT_EQ(budget.availableBytes(Kind::ComputedStyle), 0u);
}

TEST(DocumentResourceFamilyBudgetTest, RejectionIsAtomicAndLatches) {
  DocumentResourceFamilyBudget budget(MakeLimits(100, 50));
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, 30), IsTrue());

  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 21), IsFalse());
  EXPECT_THAT(budget.securityStats().retainedBytes, ElementsAre(30, 0, 0, 0, 0));
  EXPECT_EQ(budget.totalRetainedBytes(), 30u);

  budget.release(DocumentResourceFamilyBudget::Kind::ParsedPayload, 30);
  EXPECT_EQ(budget.totalRetainedBytes(), 0u);
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 1), IsFalse());
  EXPECT_EQ(budget.securityStats().retainedBytes[1], 0u);
  EXPECT_EQ(budget.securityStats().rejectedReservations, 2u);
}

TEST(DocumentResourceFamilyBudgetTest, TryReserveRefusesWithoutLatching) {
  DocumentResourceFamilyBudget budget(MakeLimits(100, 50));
  EXPECT_THAT(budget.tryReserve(DocumentResourceFamilyBudget::Kind::DecodedImage, 30), IsTrue());
  EXPECT_THAT(budget.tryReserve(DocumentResourceFamilyBudget::Kind::DecodedImage, 21), IsFalse());
  EXPECT_THAT(budget.securityStats().retainedBytes, ElementsAre(0, 0, 0, 0, 30));
  EXPECT_THAT(budget.securityStats().rejectedReservations, testing::Eq(0u));
  EXPECT_THAT(budget.tryReserve(DocumentResourceFamilyBudget::Kind::DecodedImage, 20), IsTrue())
      << "a refused request must not refuse later ones that fit";
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 0), IsTrue());
}

TEST(DocumentResourceFamilyBudgetTest, FullCachesLeaveTheWholeLimitsToContent) {
  using Kind = DocumentResourceFamilyBudget::Kind;
  DocumentResourceFamilyBudget budget(MakeLimits(/*perKindBytes=*/60, /*totalBytes=*/100));
  ASSERT_THAT(budget.tryReserveCache(60), IsTrue());
  EXPECT_THAT(budget.tryReserveCache(1), IsFalse()) << "caches must fit in the geometry limit";
  EXPECT_EQ(budget.totalRetainedBytes(), 0u);
  EXPECT_EQ(budget.availableBytes(Kind::Geometry), 60u);

  EXPECT_THAT(budget.canReserve(Kind::Geometry, 60), IsTrue());
  EXPECT_THAT(budget.reserve(Kind::Geometry, 60), IsTrue());
  EXPECT_THAT(budget.tryReserve(Kind::DecodedImage, 40), IsTrue());
  EXPECT_EQ(budget.availableBytes(Kind::ParsedPayload), 0u);
  EXPECT_THAT(budget.securityStats().retainedBytes, ElementsAre(0, 60, 0, 0, 40));
  EXPECT_EQ(budget.totalRetainedBytes(), 100u);
  EXPECT_EQ(budget.securityStats().cacheBytes, 60u);

  // The content has grown into the bytes of the caches, so what is left for them is below zero.
  EXPECT_THAT(budget.tryReserveCache(1), IsFalse());
  EXPECT_THAT(budget.tryReserveCache(std::numeric_limits<std::size_t>::max()), IsFalse());
  EXPECT_EQ(budget.securityStats().cacheBytes, 60u);
  EXPECT_EQ(budget.securityStats().rejectedReservations, 0u);
  EXPECT_THAT(budget.securityStats().rejected, IsFalse());

  budget.release(Kind::Geometry, 60);
  budget.release(Kind::DecodedImage, 40);
  EXPECT_EQ(budget.totalRetainedBytes(), 0u);
  EXPECT_EQ(budget.securityStats().cacheBytes, 60u) << "content must not release caches";
  budget.releaseCache(60);
  EXPECT_EQ(budget.securityStats().cacheBytes, 0u);
  EXPECT_THAT(budget.tryReserveCache(60), IsTrue()) << "a refused cache must not refuse later ones";
}

TEST(DocumentResourceFamilyBudgetTest, CachesGetOnlyWhatContentLeavesFree) {
  using Kind = DocumentResourceFamilyBudget::Kind;
  DocumentResourceFamilyBudget budget(MakeLimits(/*perKindBytes=*/60, /*totalBytes=*/100));
  ASSERT_THAT(budget.reserve(Kind::Geometry, 25), IsTrue());
  EXPECT_THAT(budget.tryReserveCache(36), IsFalse()) << "over the geometry limit";
  EXPECT_THAT(budget.tryReserveCache(35), IsTrue());
  budget.releaseCache(35);

  ASSERT_THAT(budget.reserve(Kind::DecodedImage, 60), IsTrue());
  EXPECT_THAT(budget.tryReserveCache(16), IsFalse()) << "over the total limit";
  EXPECT_THAT(budget.tryReserveCache(15), IsTrue());
  EXPECT_THAT(budget.securityStats().rejected, IsFalse());
}

TEST(DocumentResourceFamilyBudgetTest,
     TryReserveCacheLeavingHalfFreeKeepsHalfAvailableWithoutLatching) {
  using Kind = DocumentResourceFamilyBudget::Kind;
  DocumentResourceFamilyBudget budget(MakeLimits(/*perKindBytes=*/100, /*totalBytes=*/120));
  ASSERT_THAT(budget.reserve(Kind::Geometry, 20), IsTrue());

  // Available geometry headroom is 80, so optional caches may take at most 40.
  EXPECT_THAT(budget.tryReserveCacheLeavingHalfFree(41), IsFalse());
  EXPECT_THAT(budget.securityStats().cacheBytes, testing::Eq(0u));
  EXPECT_THAT(budget.securityStats().rejected, IsFalse());
  EXPECT_THAT(budget.securityStats().rejectedReservations, testing::Eq(0u));

  EXPECT_THAT(budget.tryReserveCacheLeavingHalfFree(40), IsTrue());
  EXPECT_THAT(budget.securityStats().cacheBytes, testing::Eq(40u));
  EXPECT_THAT(budget.tryReserveCacheLeavingHalfFree(1), IsFalse());
  EXPECT_THAT(budget.securityStats().rejected, IsFalse());
  // Ordinary caches can still claim the reserved half.
  EXPECT_THAT(budget.tryReserveCache(40), IsTrue());
  EXPECT_THAT(budget.securityStats().cacheBytes, testing::Eq(80u));
  budget.releaseCache(80);

  // Total limit narrows the family's cache share to 20 (120 - 20 - 80), so half is 10.
  ASSERT_THAT(budget.reserve(Kind::DecodedImage, 80), IsTrue());
  EXPECT_THAT(budget.tryReserveCacheLeavingHalfFree(11), IsFalse());
  EXPECT_THAT(budget.tryReserveCacheLeavingHalfFree(10), IsTrue());
  EXPECT_THAT(budget.securityStats().cacheBytes, testing::Eq(10u));

  // Content growing into the cache share leaves zero headroom without underflow or latching.
  ASSERT_THAT(budget.reserve(Kind::DecodedImage, 20), IsTrue());
  EXPECT_THAT(budget.tryReserveCacheLeavingHalfFree(1), IsFalse());
  EXPECT_THAT(budget.securityStats().rejected, IsFalse());
  budget.releaseCache(10);
  EXPECT_THAT(budget.securityStats().cacheBytes, testing::Eq(0u));
}

TEST(DocumentResourceFamilyBudgetTest, RefusedContentRefusesLaterCaches) {
  using Kind = DocumentResourceFamilyBudget::Kind;
  DocumentResourceFamilyBudget budget(MakeLimits(/*perKindBytes=*/60, /*totalBytes=*/100));
  ASSERT_THAT(budget.tryReserveCache(10), IsTrue());
  ASSERT_THAT(budget.reserve(Kind::Geometry, 61), IsFalse());
  EXPECT_THAT(budget.tryReserveCache(1), IsFalse());
  budget.releaseCache(std::numeric_limits<std::size_t>::max());
  EXPECT_EQ(budget.securityStats().cacheBytes, 0u);
  EXPECT_THAT(budget.tryReserveCache(0), IsFalse());
}

TEST(DocumentResourceFamilyBudgetTest, RejectsPerKindBoundaryWithoutChargingTotal) {
  DocumentResourceFamilyBudget budget(MakeLimits(10, 100));
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ComputedFilter, 10), IsTrue());

  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ComputedFilter, 1), IsFalse());
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::ComputedFilter), 10u);
  EXPECT_EQ(budget.totalRetainedBytes(), 10u);
}

TEST(DocumentResourceFamilyBudgetTest, TextPathWorkEpochResetsOnlyAtOutermostBoundary) {
  auto limits = MakeLimits(100, 100);
  limits.textPathMeasurementWorkUnits = 4;
  DocumentResourceFamilyBudget budget(limits);

  budget.beginTextPathMeasurementWorkEpoch();
  EXPECT_TRUE(budget.reserveTextPathMeasurementWork(3));
  budget.beginTextPathMeasurementWorkEpoch();
  EXPECT_EQ(budget.availableTextPathMeasurementWork(), 1u);
  budget.endTextPathMeasurementWorkEpoch();
  EXPECT_EQ(budget.availableTextPathMeasurementWork(), 1u);
  budget.endTextPathMeasurementWorkEpoch();

  budget.beginTextPathMeasurementWorkEpoch();
  EXPECT_EQ(budget.availableTextPathMeasurementWork(), 4u);
  EXPECT_FALSE(budget.securityStats().textPathMeasurementWorkRejected);
  budget.endTextPathMeasurementWorkEpoch();
}

TEST(DocumentResourceFamilyBudgetTest, ClipBitmapDecodeRefusalChargesNothingAndIsNotRemembered) {
  auto limits = MakeLimits(1, 1);
  limits.clipBitmapDecodeBytes = 4;
  DocumentResourceFamilyBudget budget(limits);

  EXPECT_THAT(budget.tryReserveClipBitmapDecode(3), IsTrue());
  EXPECT_THAT(budget.tryReserveClipBitmapDecode(2), IsFalse());
  EXPECT_THAT(budget.tryReserveClipBitmapDecode(std::numeric_limits<std::size_t>::max()),
              IsFalse());
  EXPECT_THAT(budget.tryReserveClipBitmapDecode(1), IsTrue());
  EXPECT_THAT(budget.tryReserveClipBitmapDecode(1), IsFalse());

  const auto stats = budget.securityStats();
  EXPECT_EQ(stats.clipBitmapDecodeBytes, 4u);
  EXPECT_EQ(stats.totalRetainedBytes, 0u);
  EXPECT_THAT(stats.rejected, IsFalse());
}

TEST(DocumentResourceFamilyBudgetTest, ClipBitmapDecodeEpochResetsOnlyAtOutermostBoundary) {
  auto limits = MakeLimits(1, 1);
  limits.clipBitmapDecodeBytes = 4;
  const auto budget = std::make_shared<DocumentResourceFamilyBudget>(limits);

  {
    const ScopedClipBitmapDecodeEpoch draw(budget);
    EXPECT_THAT(budget->tryReserveClipBitmapDecode(3), IsTrue());
    {
      const ScopedClipBitmapDecodeEpoch embedded(budget);
      EXPECT_THAT(budget->tryReserveClipBitmapDecode(2), IsFalse());
    }
    // Text path measurement has epochs of its own, which do not restart this one.
    budget->beginTextPathMeasurementWorkEpoch();
    budget->endTextPathMeasurementWorkEpoch();
    EXPECT_THAT(budget->tryReserveClipBitmapDecode(2), IsFalse());
  }

  const ScopedClipBitmapDecodeEpoch nextDraw(budget);
  EXPECT_THAT(budget->tryReserveClipBitmapDecode(4), IsTrue());
}

TEST(DocumentResourceFamilyBudgetTest, AggregateAdditionCannotOverflow) {
  constexpr std::size_t kMaximum = std::numeric_limits<std::size_t>::max();
  DocumentResourceFamilyBudget budget(MakeLimits(kMaximum, kMaximum));
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, kMaximum - 1),
              IsTrue());

  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 2), IsFalse());
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::ParsedPayload), kMaximum - 1);
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::Geometry), 0u);
  EXPECT_EQ(budget.totalRetainedBytes(), kMaximum - 1);
}

TEST(DocumentResourceFamilyBudgetTest, ReleaseUsesOnlyBytesRetainedByTheKind) {
  DocumentResourceFamilyBudget budget(MakeLimits(100, 100));
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::ParsedPayload, 20), IsTrue());
  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Geometry, 30), IsTrue());

  budget.release(DocumentResourceFamilyBudget::Kind::ParsedPayload,
                 std::numeric_limits<std::size_t>::max());
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::ParsedPayload), 0u);
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::Geometry), 30u);
  EXPECT_EQ(budget.totalRetainedBytes(), 30u);

  budget.release(DocumentResourceFamilyBudget::Kind::Geometry, 10);
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::Geometry), 20u);
  EXPECT_EQ(budget.totalRetainedBytes(), 20u);
}

TEST(DocumentResourceFamilyBudgetTest, InvalidKindFailsClosedWithoutOutOfBoundsAccess) {
  DocumentResourceFamilyBudget budget(MakeLimits(100, 100));

  EXPECT_THAT(budget.reserve(DocumentResourceFamilyBudget::Kind::Count, 1), IsFalse());
  EXPECT_EQ(budget.totalRetainedBytes(), 0u);
  EXPECT_THAT(budget.securityStats().rejected, IsTrue());
  EXPECT_EQ(budget.retainedBytes(DocumentResourceFamilyBudget::Kind::Count), 0u);
  budget.release(DocumentResourceFamilyBudget::Kind::Count, 1);
  EXPECT_EQ(budget.totalRetainedBytes(), 0u);
}

TEST(DocumentResourceFamilyBudgetTest, ConcurrentReleaseReserveAndStatsStayExact) {
  using Kind = DocumentResourceFamilyBudget::Kind;
  DocumentResourceFamilyBudget budget(MakeLimits(2, 2));

  for (int iteration = 0; iteration < 1000; ++iteration) {
    ASSERT_TRUE(budget.reserve(Kind::ComputedStyle, 1));
    std::barrier start(2);
    std::thread releaser([&] {
      start.arrive_and_wait();
      budget.release(Kind::ComputedStyle, 1);
    });
    start.arrive_and_wait();
    const bool replacementAdmitted = budget.reserve(Kind::ComputedStyle, 1);
    EXPECT_TRUE(replacementAdmitted);
    const auto snapshot = budget.securityStats();
    EXPECT_LE(snapshot.retainedBytes[static_cast<std::size_t>(Kind::ComputedStyle)], 2u);
    EXPECT_LE(snapshot.totalRetainedBytes, 2u);
    EXPECT_EQ(snapshot.totalRetainedBytes,
              snapshot.retainedBytes[static_cast<std::size_t>(Kind::ComputedStyle)]);
    releaser.join();
    EXPECT_EQ(budget.retainedBytes(Kind::ComputedStyle), 1u);
    EXPECT_EQ(budget.totalRetainedBytes(), 1u);
    budget.release(Kind::ComputedStyle, 1);
  }

  EXPECT_EQ(budget.totalRetainedBytes(), 0u);
  EXPECT_FALSE(budget.securityStats().rejected);
}

}  // namespace
}  // namespace donner::svg::components
