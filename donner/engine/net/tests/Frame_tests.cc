#include "donner/engine/net/Frame.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

namespace donner::engine {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;

TEST(FrameTests, RoundTripDataFrame) {
  Frame original;
  original.version = kFrameProtocolVersion;
  original.type = FrameType::Data;
  original.flags = 0;
  original.sequence = 42u;
  original.payload = {0x01u, 0x02u, 0xFEu, 0xFFu};

  const auto encoded = EncodeFrame(original);
  ASSERT_TRUE(encoded.has_value()) << encoded.error();
  EXPECT_EQ(encoded->size(), kFrameHeaderBytes + original.payload.size());

  const auto decoded = DecodeFrame(*encoded);
  ASSERT_TRUE(decoded.has_value()) << decoded.error();
  EXPECT_EQ(*decoded, original);
}

TEST(FrameTests, RejectsTruncatedHeader) {
  const std::array<std::uint8_t, 5> shortBytes = {1, 1, 0, 0, 0};
  const auto decoded = DecodeFrame(shortBytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, NetErrorCode::PayloadTruncated);
}

TEST(FrameTests, RejectsUnsupportedVersion) {
  std::vector<std::uint8_t> raw(kFrameHeaderBytes, 0u);
  raw[0] = 99u;
  raw[1] = static_cast<std::uint8_t>(FrameType::Data);

  const auto decoded = DecodeFrame(raw);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, NetErrorCode::UnsupportedVersion);
}

TEST(FrameTests, RejectsUnknownFrameTypeAndNonZeroFlags) {
  std::vector<std::uint8_t> badType(kFrameHeaderBytes, 0u);
  badType[0] = kFrameProtocolVersion;
  badType[1] = 200u;
  const auto decodedType = DecodeFrame(badType);
  ASSERT_FALSE(decodedType.has_value());
  EXPECT_EQ(decodedType.error().code, NetErrorCode::ProtocolError);

  std::vector<std::uint8_t> badFlags(kFrameHeaderBytes, 0u);
  badFlags[0] = kFrameProtocolVersion;
  badFlags[1] = static_cast<std::uint8_t>(FrameType::Ping);
  badFlags[3] = 1u;
  const auto decodedFlags = DecodeFrame(badFlags);
  ASSERT_FALSE(decodedFlags.has_value());
  EXPECT_EQ(decodedFlags.error().code, NetErrorCode::ProtocolError);
}

TEST(FrameTests, RejectsOversizedDeclaredLengthBeforeAllocating) {
  // Header claims 4 GiB payload while only 12 bytes are present.
  const std::array<std::uint8_t, 12> malicious = {
      kFrameProtocolVersion,
      static_cast<std::uint8_t>(FrameType::Data),
      0x00u,
      0x00u,
      0x00u,
      0x00u,
      0x00u,
      0x01u,
      0xFFu,
      0xFFu,
      0xFFu,
      0xFFu,
  };
  FrameLimits limits;
  limits.maxPayloadBytes = 1024u;

  const auto decoded = DecodeFrame(malicious, limits);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, NetErrorCode::FrameTooLarge);
}

TEST(FrameTests, RejectsLengthMismatch) {
  Frame frame;
  frame.type = FrameType::Data;
  frame.sequence = 7u;
  frame.payload = {1u, 2u, 3u, 4u};
  auto encoded = EncodeFrame(frame);
  ASSERT_TRUE(encoded.has_value());

  encoded->pop_back();
  const auto truncated = DecodeFrame(*encoded);
  ASSERT_FALSE(truncated.has_value());
  EXPECT_EQ(truncated.error().code, NetErrorCode::PayloadTruncated);

  encoded->push_back(4u);
  encoded->push_back(5u);
  const auto trailing = DecodeFrame(*encoded);
  ASSERT_FALSE(trailing.has_value());
  EXPECT_EQ(trailing.error().code, NetErrorCode::PayloadTruncated);
}

TEST(FrameTests, ResumePayloadRoundTrip) {
  const ResumePayload original{0x1122334455667788ull, 98765u};
  const std::vector<std::uint8_t> encoded = EncodeResumePayload(original);
  EXPECT_EQ(encoded.size(), kResumePayloadBytes);

  const auto decoded = DecodeResumePayload(encoded);
  ASSERT_TRUE(decoded.has_value()) << decoded.error();
  EXPECT_EQ(*decoded, original);

  const std::array<std::uint8_t, 4> bad = {1, 2, 3, 4};
  const auto badDecoded = DecodeResumePayload(bad);
  ASSERT_FALSE(badDecoded.has_value());
  EXPECT_EQ(badDecoded.error().code, NetErrorCode::ProtocolError);
}

TEST(FrameTests, Utf8Validation) {
  const std::vector<std::uint8_t> valid = {'h', 'i', ' ', 0xE2u, 0x9Cu, 0x93u};
  EXPECT_TRUE(IsValidUtf8(valid));

  const std::vector<std::uint8_t> hasNul = {'a', 0x00u, 'b'};
  EXPECT_FALSE(IsValidUtf8(hasNul));

  const std::vector<std::uint8_t> overlong = {0xC0u, 0xAFu};
  EXPECT_FALSE(IsValidUtf8(overlong));

  const std::vector<std::uint8_t> surrogate = {0xEDu, 0xA0u, 0x80u};
  EXPECT_FALSE(IsValidUtf8(surrogate));

  const std::vector<std::uint8_t> truncated = {0xF0u, 0x9Fu, 0x98u};
  EXPECT_FALSE(IsValidUtf8(truncated));
}

TEST(FrameTests, EncodeRejectsOversizedPayload) {
  Frame frame;
  frame.payload.assign(65u, 0xAAu);
  FrameLimits limits;
  limits.maxPayloadBytes = 64u;

  const auto encoded = EncodeFrame(frame, limits);
  ASSERT_FALSE(encoded.has_value());
  EXPECT_THAT(encoded.error().code, Eq(NetErrorCode::FrameTooLarge));
  EXPECT_THAT(std::vector<std::uint8_t>({1, 2}), ElementsAre(1, 2));
}

}  // namespace
}  // namespace donner::engine
