#include "donner/lottie/DotLottie.h"

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/Utf8.h"
#include "donner/lottie/JsonParser.h"

namespace donner::lottie {
namespace {

constexpr std::uint32_t kLocalFileHeaderSig = 0x04034B50u;
constexpr std::uint32_t kCentralDirHeaderSig = 0x02014B50u;
constexpr std::uint32_t kEndOfCentralDirSig = 0x06054B50u;
constexpr std::size_t kEocdFixedSize = 22u;
constexpr std::size_t kMaxEocdCommentBytes = 65535u;
constexpr std::size_t kCentralDirFixedSize = 46u;
constexpr std::size_t kLocalHeaderFixedSize = 30u;
constexpr std::uint16_t kEncryptedFlagBit = 0x0001u;
constexpr std::uint16_t kDataDescriptorFlagBit = 0x0008u;
constexpr std::size_t kMaxManifestBytes = 1024u * 1024u;
constexpr std::uint16_t kCompressionStored = 0u;
constexpr std::uint16_t kCompressionDeflated = 8u;

std::string_view BytesToStringView(std::span<const std::uint8_t> bytes) {
  if (bytes.empty()) {
    return {};
  }
  return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::uint16_t ReadLe16(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(bytes[offset]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1]) << 8);
}

std::uint32_t ReadLe32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

struct ZipEntry {
  std::string path;
  std::uint16_t flags = 0;
  std::uint16_t method = 0;
  std::uint32_t crc = 0;
  std::uint32_t compressedSize = 0;
  std::uint32_t uncompressedSize = 0;
  std::uint32_t localHeaderOffset = 0;
};

struct EocdInfo {
  std::size_t offset = 0;
  std::uint16_t totalEntries = 0;
  std::uint32_t centralDirSize = 0;
  std::uint32_t centralDirOffset = 0;
};

bool HasUnsafePathChars(std::string_view path) {
  for (char ch : path) {
    if (ch == '\0' || ch == '\\') {
      return true;
    }
  }
  return false;
}

bool HasSafePathSegments(std::string_view path) {
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t slash = path.find('/', start);
    const std::size_t end = (slash == std::string_view::npos) ? path.size() : slash;
    const std::string_view segment = path.substr(start, end - start);
    if (segment.empty() || segment == "." || segment == "..") {
      return false;
    }
    if (slash == std::string_view::npos) {
      return true;
    }
    start = slash + 1;
  }
  return true;
}

bool IsSafeEntryPath(std::string_view path, std::size_t maxPathBytes) {
  if (path.empty() || path.size() > maxPathBytes) {
    return false;
  }
  if (path.front() == '/' || path.back() == '/') {
    return false;
  }
  return Utf8::IsValidString(path) && !HasUnsafePathChars(path) && HasSafePathSegments(path);
}

bool ExceedsCompressionRatio(std::size_t compressedSize, std::size_t uncompressedSize,
                             const DotLottieLimits& limits) {
  if (uncompressedSize <= limits.compressionRatioFloorBytes) {
    return false;
  }
  if (compressedSize == 0) {
    return true;
  }
  if (limits.maxCompressionRatio > 0 &&
      compressedSize > std::numeric_limits<std::size_t>::max() / limits.maxCompressionRatio) {
    return false;
  }
  return uncompressedSize > compressedSize * limits.maxCompressionRatio;
}

std::optional<std::size_t> FindEocd(std::span<const std::uint8_t> archive) {
  if (archive.size() < kEocdFixedSize) {
    return std::nullopt;
  }
  const std::size_t maxSearch = std::min(archive.size(), kEocdFixedSize + kMaxEocdCommentBytes);
  const std::size_t minOffset = archive.size() - maxSearch;
  std::size_t offset = archive.size() - kEocdFixedSize;
  while (true) {
    if (ReadLe32(archive, offset) == kEndOfCentralDirSig &&
        offset + kEocdFixedSize + ReadLe16(archive, offset + 20) == archive.size()) {
      return offset;
    }
    if (offset == minOffset) {
      break;
    }
    --offset;
  }
  return std::nullopt;
}

std::variant<EocdInfo, DotLottieError> ParseEocd(std::span<const std::uint8_t> archive,
                                                 const DotLottieLimits& limits) {
  const std::optional<std::size_t> eocdOffset = FindEocd(archive);
  if (!eocdOffset.has_value()) {
    return DotLottieError{DotLottieError::Code::InvalidArchive, "Missing ZIP end-of-directory"};
  }
  const std::uint16_t diskNumber = ReadLe16(archive, *eocdOffset + 4);
  const std::uint16_t centralDisk = ReadLe16(archive, *eocdOffset + 6);
  const std::uint16_t entriesOnDisk = ReadLe16(archive, *eocdOffset + 8);
  const EocdInfo info{
      .offset = *eocdOffset,
      .totalEntries = ReadLe16(archive, *eocdOffset + 10),
      .centralDirSize = ReadLe32(archive, *eocdOffset + 12),
      .centralDirOffset = ReadLe32(archive, *eocdOffset + 16),
  };
  if (diskNumber != 0 || centralDisk != 0 || entriesOnDisk != info.totalEntries) {
    return DotLottieError{DotLottieError::Code::UnsupportedFeature,
                          "Multi-disk ZIP archives are not supported"};
  }
  if (info.totalEntries == 0xFFFFu || info.centralDirSize == 0xFFFFFFFFu ||
      info.centralDirOffset == 0xFFFFFFFFu) {
    return DotLottieError{DotLottieError::Code::UnsupportedFeature,
                          "ZIP64 archives are not supported"};
  }
  if (info.totalEntries > limits.maxEntries) {
    return DotLottieError{DotLottieError::Code::TooManyEntries,
                          "ZIP archive exceeds maximum entry count"};
  }
  if (static_cast<std::uint64_t>(info.centralDirOffset) + info.centralDirSize > info.offset) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "ZIP central directory bounds are invalid"};
  }
  return info;
}

std::optional<DotLottieError> ValidateZipEntry(const ZipEntry& entry) {
  if ((entry.flags & kEncryptedFlagBit) != 0) {
    return DotLottieError{DotLottieError::Code::UnsupportedFeature,
                          "Encrypted ZIP entries are not supported"};
  }
  if (entry.compressedSize == 0xFFFFFFFFu || entry.uncompressedSize == 0xFFFFFFFFu ||
      entry.localHeaderOffset == 0xFFFFFFFFu) {
    return DotLottieError{DotLottieError::Code::UnsupportedFeature,
                          "ZIP64 entry fields are not supported"};
  }
  return std::nullopt;
}

std::variant<std::optional<ZipEntry>, DotLottieError> ParseCentralDirEntry(
    std::span<const std::uint8_t> archive, std::size_t& cursor, std::size_t end,
    const DotLottieLimits& limits) {
  if (cursor + kCentralDirFixedSize > end || ReadLe32(archive, cursor) != kCentralDirHeaderSig) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "Malformed ZIP central directory entry"};
  }
  ZipEntry entry;
  entry.flags = ReadLe16(archive, cursor + 8);
  entry.method = ReadLe16(archive, cursor + 10);
  entry.crc = ReadLe32(archive, cursor + 16);
  entry.compressedSize = ReadLe32(archive, cursor + 20);
  entry.uncompressedSize = ReadLe32(archive, cursor + 24);
  const std::uint16_t nameLen = ReadLe16(archive, cursor + 28);
  const std::uint16_t extraLen = ReadLe16(archive, cursor + 30);
  const std::uint16_t commentLen = ReadLe16(archive, cursor + 32);
  entry.localHeaderOffset = ReadLe32(archive, cursor + 42);

  const std::size_t metaEnd = cursor + kCentralDirFixedSize + nameLen + extraLen + commentLen;
  if (metaEnd > end) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "Truncated ZIP central directory metadata"};
  }
  if (std::optional<DotLottieError> error = ValidateZipEntry(entry)) {
    return *error;
  }
  entry.path.assign(reinterpret_cast<const char*>(archive.data() + cursor + kCentralDirFixedSize),
                    nameLen);
  cursor = metaEnd;

  // INVARIANT: Validate directory entry names before skipping so traversal names are rejected.
  if (!entry.path.empty() && entry.path.back() == '/') {
    const std::string_view dirPath(entry.path.data(), entry.path.size() - 1);
    if (!IsSafeEntryPath(dirPath, limits.maxPathBytes)) {
      return DotLottieError{DotLottieError::Code::InvalidPath, "Unsafe ZIP directory path"};
    }
    return std::optional<ZipEntry>{};
  }
  if (!IsSafeEntryPath(entry.path, limits.maxPathBytes)) {
    return DotLottieError{DotLottieError::Code::InvalidPath, "Unsafe ZIP entry path"};
  }
  return std::optional<ZipEntry>(std::move(entry));
}

std::variant<std::vector<ZipEntry>, DotLottieError> ReadCentralDirectory(
    std::span<const std::uint8_t> archive, const DotLottieLimits& limits) {
  auto eocdResult = ParseEocd(archive, limits);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&eocdResult)) {
    return *error;
  }
  const EocdInfo eocd = std::get<EocdInfo>(eocdResult);
  std::vector<ZipEntry> entries;
  entries.reserve(eocd.totalEntries);
  std::unordered_set<std::string> seenPaths;
  seenPaths.reserve(eocd.totalEntries);
  std::size_t cursor = eocd.centralDirOffset;
  const std::size_t end = eocd.centralDirOffset + eocd.centralDirSize;
  for (std::uint16_t i = 0; i < eocd.totalEntries; ++i) {
    auto entryResult = ParseCentralDirEntry(archive, cursor, end, limits);
    if (const DotLottieError* error = std::get_if<DotLottieError>(&entryResult)) {
      return *error;
    }
    auto maybeEntry = std::get<std::optional<ZipEntry>>(std::move(entryResult));
    if (!maybeEntry.has_value()) {
      continue;
    }
    if (!seenPaths.insert(maybeEntry->path).second) {
      return DotLottieError{DotLottieError::Code::DuplicateEntry,
                            "Duplicate entry path in ZIP archive"};
    }
    entries.push_back(std::move(*maybeEntry));
  }
  if (cursor != end) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "Unexpected trailing bytes in ZIP central directory"};
  }
  return entries;
}

void FeedDeflateInput(z_stream& stream, const std::uint8_t*& inPtr, std::size_t& inRemaining) {
  if (stream.avail_in != 0 || inRemaining == 0) {
    return;
  }
  const std::size_t take = std::min<std::size_t>(inRemaining, std::numeric_limits<uInt>::max());
  stream.next_in = const_cast<Bytef*>(inPtr);
  stream.avail_in = static_cast<uInt>(take);
  inPtr += take;
  inRemaining -= take;
}

std::optional<DotLottieError> CheckDeflateStep(int status, const z_stream& stream,
                                               std::size_t inRemaining, std::size_t produced) {
  if (status != Z_OK && status != Z_STREAM_END) {
    return DotLottieError{DotLottieError::Code::DecompressionFailed,
                          "Corrupt DEFLATE stream in ZIP entry"};
  }
  if (status == Z_OK && stream.avail_in == 0 && inRemaining == 0 && produced == 0) {
    return DotLottieError{DotLottieError::Code::DecompressionFailed,
                          "Truncated DEFLATE stream in ZIP entry"};
  }
  return std::nullopt;
}

std::variant<std::vector<std::uint8_t>, DotLottieError> InflateRawDeflate(
    std::span<const std::uint8_t> compressed, std::size_t maxOutputBytes,
    std::size_t expectedOutputBytes, DotLottieError::Code budgetCode) {
  if (expectedOutputBytes > maxOutputBytes) {
    return DotLottieError{budgetCode, "ZIP entry uncompressed size exceeds limit"};
  }
  z_stream stream{};
  if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
    return DotLottieError{DotLottieError::Code::DecompressionFailed,
                          "Failed to initialize DEFLATE decoder"};
  }
  std::vector<std::uint8_t> output;
  output.reserve(std::min<std::size_t>(expectedOutputBytes, 64u * 1024u));
  std::uint8_t chunk[16u * 1024u];
  std::size_t inRemaining = compressed.size();
  const std::uint8_t* inPtr = compressed.data();
  int status = Z_OK;
  while (status != Z_STREAM_END) {
    FeedDeflateInput(stream, inPtr, inRemaining);
    stream.next_out = chunk;
    stream.avail_out = static_cast<uInt>(sizeof(chunk));
    status = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = sizeof(chunk) - stream.avail_out;
    if (produced > maxOutputBytes - output.size()) {
      inflateEnd(&stream);
      return DotLottieError{budgetCode, "Inflated ZIP entry exceeds maximum byte size"};
    }
    output.insert(output.end(), chunk, chunk + produced);
    if (std::optional<DotLottieError> stepErr =
            CheckDeflateStep(status, stream, inRemaining, produced)) {
      inflateEnd(&stream);
      return *stepErr;
    }
  }
  const bool hasTrailingCompressedBytes = (stream.avail_in != 0 || inRemaining != 0);
  inflateEnd(&stream);
  if (hasTrailingCompressedBytes) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "Unexpected trailing compressed bytes in ZIP entry"};
  }
  return output;
}

std::optional<DotLottieError> ValidateLocalHeaderMatchesCentral(
    std::span<const std::uint8_t> archive, std::size_t localOffset, const ZipEntry& entry) {
  const std::uint16_t localFlags = ReadLe16(archive, localOffset + 6);
  const std::uint16_t localMethod = ReadLe16(archive, localOffset + 8);
  if ((localFlags & kEncryptedFlagBit) != 0) {
    return DotLottieError{DotLottieError::Code::UnsupportedFeature,
                          "Encrypted ZIP local header is not supported"};
  }
  if (localMethod != entry.method) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "ZIP local compression method does not match central directory"};
  }
  if ((localFlags & kDataDescriptorFlagBit) == 0 && (entry.flags & kDataDescriptorFlagBit) == 0) {
    if (ReadLe32(archive, localOffset + 14) != entry.crc ||
        ReadLe32(archive, localOffset + 18) != entry.compressedSize ||
        ReadLe32(archive, localOffset + 22) != entry.uncompressedSize) {
      return DotLottieError{DotLottieError::Code::InvalidArchive,
                            "ZIP local header metadata does not match central directory"};
    }
  }
  return std::nullopt;
}

std::variant<std::span<const std::uint8_t>, DotLottieError> ResolveLocalPayload(
    std::span<const std::uint8_t> archive, const ZipEntry& entry) {
  if (static_cast<std::uint64_t>(entry.localHeaderOffset) + kLocalHeaderFixedSize >
      archive.size()) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "ZIP local file header out of bounds"};
  }
  const std::size_t localOffset = entry.localHeaderOffset;
  if (ReadLe32(archive, localOffset) != kLocalFileHeaderSig) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "Invalid ZIP local file header signature"};
  }
  if (auto mismatch = ValidateLocalHeaderMatchesCentral(archive, localOffset, entry)) {
    return *mismatch;
  }
  const std::uint16_t localNameLen = ReadLe16(archive, localOffset + 26);
  const std::uint16_t localExtraLen = ReadLe16(archive, localOffset + 28);
  const std::uint64_t dataOffset = static_cast<std::uint64_t>(localOffset) + kLocalHeaderFixedSize +
                                   localNameLen + localExtraLen;
  if (dataOffset > archive.size() || entry.compressedSize > archive.size() - dataOffset) {
    return DotLottieError{DotLottieError::Code::InvalidArchive, "ZIP entry payload out of bounds"};
  }
  const std::string_view localName(
      reinterpret_cast<const char*>(archive.data() + localOffset + kLocalHeaderFixedSize),
      localNameLen);
  if (localName != entry.path) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "ZIP local file name does not match central directory"};
  }
  return archive.subspan(static_cast<std::size_t>(dataOffset), entry.compressedSize);
}

std::uint32_t ComputeCrc32(std::span<const std::uint8_t> bytes) {
  uLong actualCrc = crc32(0L, Z_NULL, 0);
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const std::size_t chunkBytes =
        std::min<std::size_t>(bytes.size() - offset, std::numeric_limits<uInt>::max());
    actualCrc = crc32(actualCrc, bytes.data() + offset, static_cast<uInt>(chunkBytes));
    offset += chunkBytes;
  }
  return static_cast<std::uint32_t>(actualCrc);
}

std::variant<std::vector<std::uint8_t>, DotLottieError> DecodePayload(
    std::span<const std::uint8_t> payload, const ZipEntry& entry, std::size_t entryBudget,
    DotLottieError::Code budgetCode) {
  if (entry.method == kCompressionStored) {
    if (payload.size() != entry.uncompressedSize) {
      return DotLottieError{DotLottieError::Code::InvalidArchive, "Stored ZIP entry size mismatch"};
    }
    if (payload.size() > entryBudget) {
      return DotLottieError{budgetCode, "ZIP extraction exceeds uncompressed size limit"};
    }
    return std::vector<std::uint8_t>(payload.begin(), payload.end());
  }
  if (entry.method == kCompressionDeflated) {
    auto inflated = InflateRawDeflate(payload, entryBudget, entry.uncompressedSize, budgetCode);
    if (const DotLottieError* error = std::get_if<DotLottieError>(&inflated)) {
      return *error;
    }
    auto output = std::get<std::vector<std::uint8_t>>(std::move(inflated));
    if (output.size() != entry.uncompressedSize) {
      return DotLottieError{DotLottieError::Code::InvalidArchive,
                            "Deflated ZIP entry size mismatch"};
    }
    return output;
  }
  return DotLottieError{DotLottieError::Code::UnsupportedFeature,
                        "Unsupported ZIP compression method"};
}

std::variant<std::vector<std::uint8_t>, DotLottieError> ExtractEntry(
    std::span<const std::uint8_t> archive, const ZipEntry& entry, const DotLottieLimits& limits,
    std::size_t maxEntryOverride, std::size_t& totalExtractedBytes) {
  const std::size_t entryCap = std::min(limits.maxEntryUncompressedBytes, maxEntryOverride);
  if (entry.uncompressedSize > entryCap) {
    return DotLottieError{DotLottieError::Code::EntryTooLarge,
                          "ZIP entry exceeds maximum uncompressed size"};
  }
  if (ExceedsCompressionRatio(entry.compressedSize, entry.uncompressedSize, limits)) {
    return DotLottieError{DotLottieError::Code::CompressionRatioExceeded,
                          "ZIP entry exceeds maximum compression ratio"};
  }
  auto payloadResult = ResolveLocalPayload(archive, entry);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&payloadResult)) {
    return *error;
  }
  const std::size_t remainingBudget = limits.maxTotalUncompressedBytes - totalExtractedBytes;
  const bool limitedByTotal = remainingBudget < entryCap;
  const DotLottieError::Code budgetCode = limitedByTotal ? DotLottieError::Code::TotalSizeExceeded
                                                         : DotLottieError::Code::EntryTooLarge;
  auto decoded = DecodePayload(std::get<std::span<const std::uint8_t>>(payloadResult), entry,
                               std::min(entryCap, remainingBudget), budgetCode);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&decoded)) {
    return *error;
  }
  auto output = std::get<std::vector<std::uint8_t>>(std::move(decoded));
  if (ExceedsCompressionRatio(entry.compressedSize, output.size(), limits)) {
    return DotLottieError{DotLottieError::Code::CompressionRatioExceeded,
                          "Inflated ZIP entry exceeds compression ratio limit"};
  }
  if (ComputeCrc32(output) != entry.crc) {
    return DotLottieError{DotLottieError::Code::CrcMismatch, "ZIP entry CRC-32 mismatch"};
  }
  totalExtractedBytes += output.size();
  return output;
}

const ZipEntry* FindEntry(const std::vector<ZipEntry>& entries, std::string_view path) {
  for (const ZipEntry& entry : entries) {
    if (entry.path == path) {
      return &entry;
    }
  }
  return nullptr;
}

bool IsMatchingManifestId(const JsonValue& item, std::string_view requestedId,
                          std::size_t maxPathBytes, std::string& outId) {
  const JsonValue* idVal = item.find("id");
  const std::string* idStr = idVal != nullptr ? idVal->asString() : nullptr;
  if (idStr == nullptr || !IsSafeEntryPath(*idStr, maxPathBytes) ||
      idStr->find('/') != std::string::npos) {
    return false;
  }
  if (!requestedId.empty() && *idStr != requestedId) {
    return false;
  }
  outId = *idStr;
  return true;
}

std::optional<std::string> ExtractInitialAnimationId(const JsonValue& manifest,
                                                     std::size_t maxPathBytes) {
  const JsonValue* initial = manifest.find("initial");
  const JsonValue* anim = initial != nullptr ? initial->find("animation") : nullptr;
  const std::string* idStr = anim != nullptr ? anim->asString() : nullptr;
  if (idStr == nullptr || !IsSafeEntryPath(*idStr, maxPathBytes) ||
      idStr->find('/') != std::string::npos) {
    return std::nullopt;
  }
  return *idStr;
}

std::optional<std::string> FindMatchingId(const JsonValue::Array& list,
                                          std::string_view requestedId, std::size_t maxPathBytes) {
  std::string matchedId;
  for (const JsonValue& item : list) {
    if (IsMatchingManifestId(item, requestedId, maxPathBytes, matchedId)) {
      return matchedId;
    }
  }
  return std::nullopt;
}

/// Extract the \p entry `manifest.json` and parse it. The result is null if it is not valid JSON.
std::variant<JsonValue, DotLottieError> ReadManifest(std::span<const std::uint8_t> archive,
                                                     const ZipEntry& entry,
                                                     const DotLottieLimits& limits,
                                                     std::size_t& totalExtractedBytes) {
  auto extracted = ExtractEntry(archive, entry, limits, kMaxManifestBytes, totalExtractedBytes);
  if (DotLottieError* error = std::get_if<DotLottieError>(&extracted)) {
    return std::move(*error);
  }
  JsonLimits jsonLimits;
  jsonLimits.maxBytes = std::min(limits.maxEntryUncompressedBytes, kMaxManifestBytes);
  jsonLimits.maxDepth = limits.maxJsonDepth;
  jsonLimits.maxNodes = 16384u;
  jsonLimits.maxStringBytes = 1024u;
  jsonLimits.maxTotalStringBytes = 256u * 1024u;

  JsonResult parsed =
      ParseJson(BytesToStringView(std::get<std::vector<std::uint8_t>>(extracted)), jsonLimits);
  if (const JsonError* error = std::get_if<JsonError>(&parsed)) {
    if (IsLimit(error->code)) {
      return DotLottieError{DotLottieError::Code::ManifestTooComplex,
                            "manifest.json exceeds a limit: " + error->message};
    }
    return JsonValue();
  }
  return std::get<JsonValue>(std::move(parsed));
}

std::optional<std::string> SelectAnimationIdFromManifest(const JsonValue& manifest,
                                                         std::string_view requestedId,
                                                         const DotLottieLimits& limits) {
  const JsonValue* animations = manifest.find("animations");
  const JsonValue::Array* list = animations != nullptr ? animations->asArray() : nullptr;
  if (list == nullptr) {
    return std::nullopt;
  }
  if (!requestedId.empty()) {
    return FindMatchingId(*list, requestedId, limits.maxPathBytes);
  }
  // SPEC: dotLottie v2 manifest `initial.animation` selects the default animation when present.
  if (const std::optional<std::string> initialId =
          ExtractInitialAnimationId(manifest, limits.maxPathBytes)) {
    if (auto matched = FindMatchingId(*list, *initialId, limits.maxPathBytes)) {
      return matched;
    }
  }
  return FindMatchingId(*list, {}, limits.maxPathBytes);
}

}  // namespace

bool LooksLikeDotLottie(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 4) {
    return false;
  }
  const std::uint32_t sig = ReadLe32(bytes, 0);
  return sig == kLocalFileHeaderSig || sig == kEndOfCentralDirSig;
}

std::variant<DotLottieContent, DotLottieError> ExtractDotLottieAnimation(
    std::span<const std::uint8_t> archive, std::string_view animationId,
    const DotLottieLimits& limits) {
  if (archive.size() > limits.maxArchiveBytes) {
    return DotLottieError{DotLottieError::Code::ArchiveTooLarge,
                          ".lottie archive exceeds maximum compressed size"};
  }
  if (!LooksLikeDotLottie(archive)) {
    return DotLottieError{DotLottieError::Code::InvalidArchive,
                          "Input does not start with a ZIP signature"};
  }
  auto entriesResult = ReadCentralDirectory(archive, limits);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&entriesResult)) {
    return *error;
  }
  const std::vector<ZipEntry> entries = std::get<std::vector<ZipEntry>>(std::move(entriesResult));
  const ZipEntry* manifestEntry = FindEntry(entries, "manifest.json");
  if (manifestEntry == nullptr) {
    return DotLottieError{DotLottieError::Code::MissingManifest,
                          ".lottie archive is missing manifest.json"};
  }
  std::size_t totalExtractedBytes = 0;
  const auto manifestResult = ReadManifest(archive, *manifestEntry, limits, totalExtractedBytes);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&manifestResult)) {
    return *error;
  }
  const std::optional<std::string> selectedId =
      SelectAnimationIdFromManifest(std::get<JsonValue>(manifestResult), animationId, limits);
  if (!selectedId.has_value()) {
    return DotLottieError{DotLottieError::Code::AnimationNotFound,
                          "Requested animation id was not found in manifest.json"};
  }
  const ZipEntry* animationEntry = FindEntry(entries, "animations/" + *selectedId + ".json");
  if (animationEntry == nullptr) {
    animationEntry = FindEntry(entries, "a/" + *selectedId + ".json");
  }
  if (animationEntry == nullptr) {
    return DotLottieError{DotLottieError::Code::AnimationNotFound,
                          "Manifest animation JSON entry is missing from .lottie archive"};
  }
  auto jsonResult = ExtractEntry(archive, *animationEntry, limits, limits.maxEntryUncompressedBytes,
                                 totalExtractedBytes);
  if (const DotLottieError* error = std::get_if<DotLottieError>(&jsonResult)) {
    return *error;
  }
  return DotLottieContent{
      .animationId = *selectedId,
      .animationJson = std::get<std::vector<std::uint8_t>>(std::move(jsonResult)),
  };
}

}  // namespace donner::lottie
