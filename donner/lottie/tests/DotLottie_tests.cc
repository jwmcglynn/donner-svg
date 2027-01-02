#include "donner/lottie/DotLottie.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace donner::lottie {
namespace {

using testing::Eq;
using testing::NotNull;

void AppendLe16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void AppendLe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

std::vector<std::uint8_t> RawDeflate(std::string_view input) {
  z_stream stream{};
  const int initStatus =
      deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
  if (initStatus != Z_OK) {
    ADD_FAILURE() << "deflateInit2 failed: " << initStatus;
    return {};
  }
  std::vector<std::uint8_t> out(deflateBound(&stream, static_cast<uLong>(input.size())));
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = out.data();
  stream.avail_out = static_cast<uInt>(out.size());
  const int finishStatus = deflate(&stream, Z_FINISH);
  if (finishStatus != Z_STREAM_END) {
    ADD_FAILURE() << "deflate failed: " << finishStatus;
    deflateEnd(&stream);
    return {};
  }
  out.resize(stream.total_out);
  deflateEnd(&stream);
  return out;
}

struct TestZipEntry {
  std::string path;
  std::string data;
  bool compress = false;
  std::uint16_t flags = 0;
  std::uint16_t localMethodOverride = 0;
  bool useLocalMethodOverride = false;
  std::uint32_t crcOverride = 0;
  bool useCrcOverride = false;
  std::uint8_t extraTrailingCompressedByte = 0;
  bool appendTrailingCompressedByte = false;
};

std::vector<std::uint8_t> BuildZip(const std::vector<TestZipEntry>& entries) {
  std::vector<std::uint8_t> archive;
  std::vector<std::uint8_t> central;

  for (const TestZipEntry& entry : entries) {
    const std::uint32_t localOffset = static_cast<std::uint32_t>(archive.size());
    const std::uint32_t crc =
        entry.useCrcOverride
            ? entry.crcOverride
            : static_cast<std::uint32_t>(crc32(crc32(0L, Z_NULL, 0),
                                               reinterpret_cast<const Bytef*>(entry.data.data()),
                                               static_cast<uInt>(entry.data.size())));
    std::vector<std::uint8_t> payload =
        entry.compress ? RawDeflate(entry.data)
                       : std::vector<std::uint8_t>(entry.data.begin(), entry.data.end());
    if (entry.appendTrailingCompressedByte) {
      payload.push_back(entry.extraTrailingCompressedByte);
    }
    const std::uint16_t method = entry.compress ? 8u : 0u;
    const std::uint16_t localMethod =
        entry.useLocalMethodOverride ? entry.localMethodOverride : method;

    AppendLe32(archive, 0x04034B50u);
    AppendLe16(archive, 20u);
    AppendLe16(archive, entry.flags);
    AppendLe16(archive, localMethod);
    AppendLe16(archive, 0u);
    AppendLe16(archive, 0u);
    AppendLe32(archive, crc);
    AppendLe32(archive, static_cast<std::uint32_t>(payload.size()));
    AppendLe32(archive, static_cast<std::uint32_t>(entry.data.size()));
    AppendLe16(archive, static_cast<std::uint16_t>(entry.path.size()));
    AppendLe16(archive, 0u);
    archive.insert(archive.end(), entry.path.begin(), entry.path.end());
    archive.insert(archive.end(), payload.begin(), payload.end());

    AppendLe32(central, 0x02014B50u);
    AppendLe16(central, 20u);
    AppendLe16(central, 20u);
    AppendLe16(central, entry.flags);
    AppendLe16(central, method);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe32(central, crc);
    AppendLe32(central, static_cast<std::uint32_t>(payload.size()));
    AppendLe32(central, static_cast<std::uint32_t>(entry.data.size()));
    AppendLe16(central, static_cast<std::uint16_t>(entry.path.size()));
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe16(central, 0u);
    AppendLe32(central, 0u);
    AppendLe32(central, localOffset);
    central.insert(central.end(), entry.path.begin(), entry.path.end());
  }

  const std::uint32_t centralOffset = static_cast<std::uint32_t>(archive.size());
  archive.insert(archive.end(), central.begin(), central.end());
  AppendLe32(archive, 0x06054B50u);
  AppendLe16(archive, 0u);
  AppendLe16(archive, 0u);
  AppendLe16(archive, static_cast<std::uint16_t>(entries.size()));
  AppendLe16(archive, static_cast<std::uint16_t>(entries.size()));
  AppendLe32(archive, static_cast<std::uint32_t>(central.size()));
  AppendLe32(archive, centralOffset);
  AppendLe16(archive, 0u);
  return archive;
}

void ExpectDotLottieError(std::span<const std::uint8_t> archive, DotLottieError::Code expected,
                          std::string_view animationId = {}, const DotLottieLimits& limits = {}) {
  const auto result = ExtractDotLottieAnimation(archive, animationId, limits);
  const DotLottieError* error = std::get_if<DotLottieError>(&result);
  ASSERT_THAT(error, NotNull()) << "Expected DotLottieError " << expected;
  EXPECT_EQ(error->code, expected) << error->message;
}

TEST(DotLottieTest, ExtractsStoredAndDeflatedAnimations) {
  const std::string json = R"({"v":"5.7.0","fr":30,"ip":0,"op":60,"w":64,"h":64,"layers":[]})";
  const auto zip = BuildZip({
      {.path = "manifest.json", .data = R"({"animations":[{"id":"first"},{"id":"second"}]})"},
      {.path = "animations/first.json", .data = json, .compress = true},
      {.path = "a/second.json", .data = json, .compress = false},
  });

  const auto first = ExtractDotLottieAnimation(zip);
  const DotLottieContent* firstContent = std::get_if<DotLottieContent>(&first);
  ASSERT_THAT(firstContent, NotNull()) << std::get<DotLottieError>(first).message;
  EXPECT_THAT(firstContent->animationId, Eq("first"));
  EXPECT_THAT(std::string(firstContent->animationJson.begin(), firstContent->animationJson.end()),
              Eq(json));

  const auto second = ExtractDotLottieAnimation(zip, "second");
  const DotLottieContent* secondContent = std::get_if<DotLottieContent>(&second);
  ASSERT_THAT(secondContent, NotNull()) << std::get<DotLottieError>(second).message;
  EXPECT_THAT(secondContent->animationId, Eq("second"));
}

TEST(DotLottieTest, RejectsSecurityViolationsAndMalformedArchives) {
  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"bad"}]})"},
                           {.path = "../evil.json", .data = "{}"},
                       }),
                       DotLottieError::Code::InvalidPath);

  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"../a"}]})"},
                           {.path = "animations/a.json", .data = "{}"},
                       }),
                       DotLottieError::Code::AnimationNotFound);

  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = ""},
                       }),
                       DotLottieError::Code::AnimationNotFound);

  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})"},
                           {.path = "animations/a.json",
                            .data = "{}",
                            .crcOverride = 0xDEADBEEFu,
                            .useCrcOverride = true},
                       }),
                       DotLottieError::Code::CrcMismatch);

  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})"},
                           {.path = "animations/a.json",
                            .data = "{}",
                            .compress = true,
                            .localMethodOverride = 0u,
                            .useLocalMethodOverride = true},
                       }),
                       DotLottieError::Code::InvalidArchive);

  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})"},
                           {.path = "animations/a.json",
                            .data = "{}",
                            .compress = true,
                            .appendTrailingCompressedByte = true},
                       }),
                       DotLottieError::Code::InvalidArchive);

  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})"},
                           {.path = "manifest.json", .data = "{}"},
                       }),
                       DotLottieError::Code::DuplicateEntry);

  const std::string bomb(128u * 1024u, ' ');
  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"bomb"}]})"},
                           {.path = "animations/bomb.json", .data = bomb, .compress = true},
                       }),
                       DotLottieError::Code::CompressionRatioExceeded);
}

TEST(DotLottieTest, RejectsEncryptedMissingManifestAndLimits) {
  ExpectDotLottieError(
      BuildZip({{.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})", .flags = 1u}}),
      DotLottieError::Code::UnsupportedFeature);

  ExpectDotLottieError(BuildZip({{.path = "animations/a.json", .data = "{}"}}),
                       DotLottieError::Code::MissingManifest);

  DotLottieLimits entryLimit;
  entryLimit.maxEntries = 1u;
  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})"},
                           {.path = "animations/a.json", .data = "{}"},
                       }),
                       DotLottieError::Code::TooManyEntries, {}, entryLimit);

  DotLottieLimits totalLimit;
  totalLimit.maxTotalUncompressedBytes = 40u;
  ExpectDotLottieError(BuildZip({
                           {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}]})"},
                           {.path = "animations/a.json", .data = std::string(30u, '{')},
                       }),
                       DotLottieError::Code::TotalSizeExceeded, {}, totalLimit);
}

/// A manifest over a limit is not wrong. The archive can have the animation.
TEST(DotLottieTest, TellsAManifestOverALimitFromAWrongOne) {
  const auto archive = [](const std::string& more) {
    return BuildZip({
        {.path = "manifest.json", .data = R"({"animations":[{"id":"a"}],"x":)" + more + "}"},
        {.path = "animations/a.json", .data = "{}"},
    });
  };
  const auto nested = [](std::size_t depth) {
    return std::string(depth, '[') + std::string(depth, ']');
  };
  const std::size_t depth = DotLottieLimits().maxJsonDepth;
  EXPECT_THAT(ExtractDotLottieAnimation(archive(nested(depth - 2))),
              testing::VariantWith<DotLottieContent>(testing::_));
  ExpectDotLottieError(archive(nested(depth + 1)), DotLottieError::Code::ManifestTooComplex);
  ExpectDotLottieError(archive("\"" + std::string(2000, 'x') + "\""),
                       DotLottieError::Code::ManifestTooComplex);
  ExpectDotLottieError(archive("["), DotLottieError::Code::AnimationNotFound);
}

TEST(DotLottieTest, HonorsManifestInitialAnimationWhenNoIdRequested) {
  const std::vector<std::uint8_t> archive = BuildZip({
      {.path = "manifest.json",
       .data =
           R"({"version":"2","initial":{"animation":"second"},"animations":[{"id":"first"},{"id":"second"}]})"},
      {.path = "animations/first.json", .data = R"({"nm":"first"})"},
      {.path = "animations/second.json", .data = R"({"nm":"second"})"},
  });

  const auto defaultResult = ExtractDotLottieAnimation(archive);
  const DotLottieContent* defaultContent = std::get_if<DotLottieContent>(&defaultResult);
  ASSERT_THAT(defaultContent, NotNull()) << std::get<DotLottieError>(defaultResult).message;
  EXPECT_EQ(defaultContent->animationId, "second");

  const auto explicitResult = ExtractDotLottieAnimation(archive, "first");
  const DotLottieContent* explicitContent = std::get_if<DotLottieContent>(&explicitResult);
  ASSERT_THAT(explicitContent, NotNull()) << std::get<DotLottieError>(explicitResult).message;
  EXPECT_EQ(explicitContent->animationId, "first");

  const std::vector<std::uint8_t> missingInitialArchive = BuildZip({
      {.path = "manifest.json",
       .data =
           R"({"version":"2","initial":{"animation":"missing"},"animations":[{"id":"first"},{"id":"second"}]})"},
      {.path = "animations/first.json", .data = R"({"nm":"first"})"},
      {.path = "animations/second.json", .data = R"({"nm":"second"})"},
  });
  const auto fallbackResult = ExtractDotLottieAnimation(missingInitialArchive);
  const DotLottieContent* fallbackContent = std::get_if<DotLottieContent>(&fallbackResult);
  ASSERT_THAT(fallbackContent, NotNull()) << std::get<DotLottieError>(fallbackResult).message;
  EXPECT_EQ(fallbackContent->animationId, "first");
}

}  // namespace
}  // namespace donner::lottie
