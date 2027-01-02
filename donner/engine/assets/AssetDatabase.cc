#include "donner/engine/assets/AssetDatabase.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonSerializer.h"

namespace donner::engine {
namespace {

constexpr std::string_view kMetaSuffix = ".meta.json";

ParseDiagnostic AssetError(std::string_view message) {
  return ParseDiagnostic::Error(RcString(message), FileOffset::Offset(0));
}

uint64_t Fnv1aUpdate(uint64_t hash, std::string_view bytes) {
  for (char c : bytes) {
    hash ^= static_cast<uint8_t>(c);
    hash *= 0x100000001b3ULL;
  }
  return hash;
}

uint64_t Fnv1a(std::string_view bytes) {
  return Fnv1aUpdate(0xcbf29ce484222325ULL, bytes);
}

std::string ToLowerAscii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

bool EndsWith(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool HasUrlScheme(std::string_view path) {
  for (size_t i = 0; i < path.size(); ++i) {
    const char c = path[i];
    if (c == ':') {
      return i > 0;
    }
    if (c == '/' || c == '\\') {
      return false;
    }
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (i > 0 && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'));
    if (!ok) {
      return false;
    }
  }
  return false;
}

ParseResult<std::string> ReadFileBounded(const std::filesystem::path& path, size_t maxBytes) {
  std::error_code ec;
  const bool isReg = std::filesystem::is_regular_file(path, ec);
  if (ec || !isReg) {
    return AssetError(std::format("asset file does not exist or is not a regular file: '{}'",
                                  path.filename().string()));
  }
  const uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec) {
    return AssetError("failed to query asset file size");
  }
  if (size > maxBytes) {
    return AssetError(std::format("file exceeds maximum allowed size of {} bytes", maxBytes));
  }

  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return AssetError("failed to open file for reading");
  }

  std::string out;
  out.reserve(static_cast<size_t>(size));
  std::array<char, 8192> chunk{};
  while (input.good()) {
    input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const std::streamsize got = input.gcount();
    if (got <= 0) {
      break;
    }
    if (out.size() + static_cast<size_t>(got) > maxBytes) {
      return AssetError(std::format("file grew past maximum allowed size of {} bytes", maxBytes));
    }
    out.append(chunk.data(), static_cast<size_t>(got));
  }
  if (input.bad()) {
    return AssetError("I/O error while reading file");
  }
  return out;
}

}  // namespace

std::ostream& operator<<(std::ostream& os, AssetType type) {
  return os << AssetTypeName(type);
}

std::string_view AssetTypeName(AssetType type) {
  switch (type) {
    case AssetType::Svg: return "svg";
    case AssetType::Gltf: return "gltf";
    case AssetType::Audio: return "audio";
    case AssetType::Rig: return "rig";
    case AssetType::Particles: return "particles";
    case AssetType::Scene: return "scene";
    case AssetType::Prefab: return "prefab";
  }
  return "unknown";
}

std::optional<AssetType> ParseAssetType(std::string_view name) {
  if (name == "svg") {
    return AssetType::Svg;
  }
  if (name == "gltf") {
    return AssetType::Gltf;
  }
  if (name == "audio") {
    return AssetType::Audio;
  }
  if (name == "rig") {
    return AssetType::Rig;
  }
  if (name == "particles") {
    return AssetType::Particles;
  }
  if (name == "scene") {
    return AssetType::Scene;
  }
  if (name == "prefab") {
    return AssetType::Prefab;
  }
  return std::nullopt;
}

std::optional<AssetType> InferAssetTypeFromPath(std::string_view relativePath) {
  const std::string lower = ToLowerAscii(relativePath);
  if (EndsWith(lower, kMetaSuffix)) {
    return std::nullopt;
  }
  if (EndsWith(lower, ".prefab.svg") || EndsWith(lower, ".prefab.json")) {
    return AssetType::Prefab;
  }
  if (EndsWith(lower, ".scene.svg") || EndsWith(lower, ".scene.json")) {
    return AssetType::Scene;
  }
  if (EndsWith(lower, ".rig.svg") || EndsWith(lower, ".rig.json")) {
    return AssetType::Rig;
  }
  if (EndsWith(lower, ".particles.json") || EndsWith(lower, ".particles.svg")) {
    return AssetType::Particles;
  }
  if (EndsWith(lower, ".svg")) {
    return AssetType::Svg;
  }
  if (EndsWith(lower, ".gltf") || EndsWith(lower, ".glb")) {
    return AssetType::Gltf;
  }
  if (EndsWith(lower, ".wav") || EndsWith(lower, ".mp3") || EndsWith(lower, ".ogg") ||
      EndsWith(lower, ".flac")) {
    return AssetType::Audio;
  }
  return std::nullopt;
}

std::string AssetId::toHex() const {
  return std::format("{:016x}", value);
}

std::optional<AssetId> AssetId::FromHex(std::string_view hex) {
  if (hex.size() != 16u) {
    return std::nullopt;
  }
  uint64_t val = 0;
  for (char c : hex) {
    uint64_t digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<uint64_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<uint64_t>(10 + (c - 'a'));
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<uint64_t>(10 + (c - 'A'));
    } else {
      return std::nullopt;
    }
    val = (val << 4u) | digit;
  }
  if (val == 0) {
    return std::nullopt;
  }
  return AssetId{val};
}

std::ostream& operator<<(std::ostream& os, AssetChangeKind kind) {
  switch (kind) {
    case AssetChangeKind::Added: return os << "Added";
    case AssetChangeKind::Modified: return os << "Modified";
    case AssetChangeKind::Removed: return os << "Removed";
    case AssetChangeKind::Moved: return os << "Moved";
  }
  return os << "Unknown";
}

AssetDatabase::AssetDatabase(std::filesystem::path canonicalRoot, AssetLimits limits)
    : root_(std::move(canonicalRoot)), limits_(limits) {}

ParseResult<AssetDatabase> AssetDatabase::Open(const std::filesystem::path& projectRoot,
                                               const AssetLimits& limits) {
  if (projectRoot.empty()) {
    return AssetError("project root path is empty");
  }
  std::error_code ec;
  const bool exists = std::filesystem::exists(projectRoot, ec);
  if (ec || !exists) {
    return AssetError("project root directory does not exist");
  }
  const bool isDir = std::filesystem::is_directory(projectRoot, ec);
  if (ec || !isDir) {
    return AssetError("project root is not a directory");
  }
  std::filesystem::path canonical = std::filesystem::canonical(projectRoot, ec);
  if (ec) {
    return AssetError("failed to canonicalize project root");
  }
  return AssetDatabase(std::move(canonical), limits);
}

std::filesystem::path AssetDatabase::MetaPathFor(const std::filesystem::path& assetPath) {
  std::filesystem::path result = assetPath;
  result += ".meta.json";
  return result;
}

bool AssetDatabase::isInsideRoot(const std::filesystem::path& canonicalPath) const {
  auto rootIt = root_.begin();
  auto pathIt = canonicalPath.begin();
  for (; rootIt != root_.end(); ++rootIt, ++pathIt) {
    if (pathIt == canonicalPath.end() || *rootIt != *pathIt) {
      return false;
    }
  }
  return true;
}

ParseResult<std::string> AssetDatabase::normalizeRelativePath(std::string_view relativePath) const {
  if (relativePath.empty()) {
    return AssetError("asset path must not be empty");
  }
  if (relativePath.size() > limits_.maxPathLength) {
    return AssetError("asset path exceeds maximum length");
  }
  if (relativePath.find('\0') != std::string_view::npos) {
    return AssetError("asset path contains NUL byte");
  }
  if (HasUrlScheme(relativePath)) {
    return AssetError("URL schemes are not allowed in project asset paths");
  }
  if (relativePath.front() == '/' || relativePath.front() == '\\') {
    return AssetError("absolute paths are not allowed outside the project root");
  }

  std::string normalized;
  normalized.reserve(relativePath.size());
  size_t pos = 0;
  while (pos < relativePath.size()) {
    size_t next = relativePath.find_first_of("/\\", pos);
    if (next == std::string_view::npos) {
      next = relativePath.size();
    }
    const std::string_view segment = relativePath.substr(pos, next - pos);
    pos = next + 1u;
    if (segment.empty() || segment == ".") {
      continue;
    }
    if (segment == "..") {
      return AssetError("path traversal ('..') is not allowed in project asset paths");
    }
    if (!normalized.empty()) {
      normalized.push_back('/');
    }
    normalized.append(segment);
  }

  if (normalized.empty()) {
    return AssetError("asset path resolves to the project root itself");
  }
  return normalized;
}

ParseResult<std::filesystem::path> AssetDatabase::resolvePath(std::string_view relativePath) const {
  ParseResult<std::string> normalized = normalizeRelativePath(relativePath);
  if (normalized.hasError()) {
    return std::move(normalized.error());
  }

  const std::filesystem::path candidate = root_ / std::filesystem::path(normalized.result());
  std::error_code ec;
  const std::filesystem::path canonical = std::filesystem::canonical(candidate, ec);
  if (ec) {
    return AssetError(std::format("asset path '{}' does not exist", normalized.result()));
  }
  if (!isInsideRoot(canonical) || canonical == root_) {
    return AssetError(std::format("asset path '{}' escapes the project root", normalized.result()));
  }
  return canonical;
}

ParseResult<std::pair<uint64_t, uint64_t>> AssetDatabase::hashRegularFile(
    const std::filesystem::path& canonicalPath, size_t maxBytes) const {
  std::error_code ec;
  const uintmax_t size = std::filesystem::file_size(canonicalPath, ec);
  if (ec) {
    return AssetError("failed to inspect asset file size");
  }
  if (size > maxBytes) {
    return AssetError(std::format("asset exceeds maximum size of {} bytes", maxBytes));
  }
  std::ifstream input(canonicalPath, std::ios::binary);
  if (!input.is_open()) {
    return AssetError("failed to open asset file");
  }
  uint64_t hash = 0xcbf29ce484222325ULL;
  uint64_t total = 0;
  std::array<char, 8192> buf{};
  while (input.good()) {
    input.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize got = input.gcount();
    if (got <= 0) {
      break;
    }
    total += static_cast<uint64_t>(got);
    if (total > maxBytes) {
      return AssetError(std::format("asset grew past maximum size of {} bytes", maxBytes));
    }
    hash = Fnv1aUpdate(hash, std::string_view(buf.data(), static_cast<size_t>(got)));
  }
  if (input.bad()) {
    return AssetError("I/O error while hashing asset file");
  }
  return std::make_pair(total, hash);
}

ParseResult<AssetDatabase::MetaData> AssetDatabase::loadMetaFile(
    const std::filesystem::path& metaPath) const {
  std::error_code ec;
  const std::filesystem::path canonicalMeta = std::filesystem::canonical(metaPath, ec);
  if (ec || !isInsideRoot(canonicalMeta)) {
    return AssetError("meta sidecar file escapes the project root");
  }
  ParseResult<std::string> raw = ReadFileBounded(canonicalMeta, limits_.maxMetaBytes);
  if (raw.hasError()) {
    return std::move(raw.error());
  }

  json::JsonLimits jsonLimits;
  jsonLimits.maxBytes = limits_.maxMetaBytes;
  jsonLimits.maxDepth = 16u;
  jsonLimits.duplicateKeys = json::DuplicateKeyPolicy::Reject;

  const json::JsonResult parsed = json::ParseJson(raw.result(), jsonLimits);
  if (const json::JsonError* err = std::get_if<json::JsonError>(&parsed)) {
    return AssetError("malformed .meta.json: " + err->message);
  }
  const json::JsonValue& root = std::get<json::JsonValue>(parsed);
  const json::JsonValue::Object* obj = root.asObject();
  if (obj == nullptr) {
    return AssetError(".meta.json root must be a JSON object");
  }

  for (const auto& member : *obj) {
    if (member.key != "version" && member.key != "id" && member.key != "type" &&
        member.key != "importSettings") {
      return AssetError(std::format("unknown field '{}' in .meta.json", member.key));
    }
  }

  const json::JsonValue* versionVal = root.find("version");
  if (versionVal == nullptr || versionVal->toUInt64() != kMetaVersion) {
    return AssetError("unsupported or missing 'version' in .meta.json");
  }

  const json::JsonValue* idVal = root.find("id");
  if (idVal == nullptr || !idVal->isString()) {
    return AssetError("missing or invalid 'id' in .meta.json");
  }
  const std::optional<AssetId> parsedId = AssetId::FromHex(*idVal->asString());
  if (!parsedId.has_value()) {
    return AssetError("invalid hexadecimal 'id' in .meta.json");
  }

  const json::JsonValue* typeVal = root.find("type");
  if (typeVal == nullptr || !typeVal->isString()) {
    return AssetError("missing or invalid 'type' in .meta.json");
  }
  const std::optional<AssetType> parsedType = ParseAssetType(*typeVal->asString());
  if (!parsedType.has_value()) {
    return AssetError(std::format("unknown asset type '{}' in .meta.json", *typeVal->asString()));
  }

  MetaData data;
  data.id = *parsedId;
  data.type = *parsedType;
  data.metaHash = Fnv1a(raw.result());

  if (const json::JsonValue* settingsVal = root.find("importSettings")) {
    if (!settingsVal->isObject()) {
      return AssetError("'importSettings' in .meta.json must be a JSON object");
    }
    data.importSettings = *settingsVal;
  } else {
    data.importSettings = json::JsonValue::MakeObject();
  }

  return data;
}

ParseResult<uint64_t> AssetDatabase::writeMetaFile(const std::filesystem::path& metaPath,
                                                   AssetId id, AssetType type,
                                                   const json::JsonValue& importSettings) const {
  json::JsonValue root = json::JsonValue::MakeObject();
  root.set("version", json::JsonValue(static_cast<uint64_t>(kMetaVersion)));
  root.set("id", json::JsonValue(id.toHex()));
  root.set("type", json::JsonValue(std::string(AssetTypeName(type))));
  if (importSettings.isObject() && !importSettings.asObject()->empty()) {
    root.set("importSettings", importSettings);
  }

  std::string serialized =
      json::SerializeJson(root, json::JsonSerializeOptions{.indent = 2, .sortObjectKeys = true});
  serialized.push_back('\n');

  std::ofstream out(metaPath, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    return AssetError("failed to write .meta.json sidecar file");
  }
  out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
  if (!out.good()) {
    return AssetError("I/O error while writing .meta.json sidecar file");
  }
  return Fnv1a(serialized);
}

AssetId AssetDatabase::allocateStableId(std::string_view relativePath,
                                        const std::map<uint64_t, std::string>& usedIds) const {
  uint64_t candidate = Fnv1aUpdate(Fnv1a("donner-engine-asset:"), relativePath);
  while (candidate == 0 || usedIds.contains(candidate) || byId_.contains(candidate)) {
    candidate = Fnv1aUpdate(candidate, ":");
    if (candidate == 0) {
      candidate = 1;
    }
  }
  return AssetId{candidate};
}

void AssetDatabase::notifyListeners(const std::vector<AssetChange>& changes) {
  if (changes.empty() || listeners_.empty()) {
    return;
  }
  // Copy listeners first so callbacks can safely subscribe or unsubscribe.
  std::vector<AssetChangeListener> snapshot;
  snapshot.reserve(listeners_.size());
  for (const auto& [id, cb] : listeners_) {
    snapshot.push_back(cb);
  }
  for (const AssetChangeListener& cb : snapshot) {
    cb(changes);
  }
}

ParseResult<std::vector<AssetChange>> AssetDatabase::refresh() {
  struct DiscoveredFile {
    std::string relativePath;
    std::filesystem::path canonicalPath;
    std::optional<AssetType> inferredType;
    bool hasMeta = false;
  };

  std::vector<DiscoveredFile> discovered;
  std::vector<std::pair<std::filesystem::path, size_t>> dirs{{root_, 0u}};

  while (!dirs.empty()) {
    const auto [currentDir, depth] = dirs.back();
    dirs.pop_back();

    std::error_code ec;
    std::filesystem::directory_iterator it(currentDir, ec);
    if (ec) {
      return AssetError("failed to iterate project directory");
    }

    std::vector<std::filesystem::directory_entry> entries;
    for (const std::filesystem::directory_entry& entry : it) {
      entries.push_back(entry);
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
      return a.path().filename() < b.path().filename();
    });

    for (const std::filesystem::directory_entry& entry : entries) {
      const std::filesystem::path entryPath = entry.path();
      const std::string filename = entryPath.filename().string();
      if (!filename.empty() && filename[0] == '.') {
        continue;
      }

      const bool isSym = entry.is_symlink(ec);
      if (ec) {
        return AssetError("failed to inspect directory entry");
      }
      const std::filesystem::path canonicalEntry = std::filesystem::canonical(entryPath, ec);
      if (ec || !isInsideRoot(canonicalEntry)) {
        return AssetError(std::format("path '{}' resolves outside the project root", filename));
      }

      if (std::filesystem::is_directory(canonicalEntry, ec)) {
        if (isSym) {
          // Refuse directory symlinks to prevent traversal cycles.
          return AssetError(std::format("directory symlink '{}' is not allowed", filename));
        }
        if (depth + 1u > limits_.maxScanDepth) {
          return AssetError("project directory exceeds maximum scan depth");
        }
        dirs.emplace_back(canonicalEntry, depth + 1u);
        continue;
      }

      if (!std::filesystem::is_regular_file(canonicalEntry, ec)) {
        continue;
      }
      if (EndsWith(ToLowerAscii(filename), kMetaSuffix)) {
        continue;
      }

      const std::filesystem::path rel = std::filesystem::relative(entryPath, root_, ec);
      if (ec) {
        return AssetError("failed to compute project-relative path");
      }
      const std::string relStr = rel.generic_string();
      if (relStr.size() > limits_.maxPathLength) {
        return AssetError("asset path exceeds maximum length");
      }

      const std::optional<AssetType> inferred = InferAssetTypeFromPath(relStr);
      const std::filesystem::path metaPath = MetaPathFor(entryPath);
      const bool hasMeta = std::filesystem::exists(metaPath, ec) && !ec;
      if (!inferred.has_value() && !hasMeta) {
        continue;
      }

      if (discovered.size() >= limits_.maxAssets) {
        return AssetError("project exceeds maximum tracked asset count");
      }
      discovered.push_back(DiscoveredFile{relStr, canonicalEntry, inferred, hasMeta});
    }
  }

  std::sort(discovered.begin(), discovered.end(),
            [](const DiscoveredFile& a, const DiscoveredFile& b) {
              return a.relativePath < b.relativePath;
            });

  // First pass: load all existing `.meta.json` files so we know all claimed IDs before allocating
  // new ones, and catch duplicate IDs across files.
  std::map<uint64_t, std::string> claimedIds;
  std::map<std::string, MetaData> loadedMetas;
  for (const DiscoveredFile& file : discovered) {
    if (!file.hasMeta) {
      continue;
    }
    const std::filesystem::path metaPath = MetaPathFor(root_ / file.relativePath);
    ParseResult<MetaData> meta = loadMetaFile(metaPath);
    if (meta.hasError()) {
      return std::move(meta.error());
    }
    if (const auto [it, inserted] = claimedIds.emplace(meta.result().id.value, file.relativePath);
        !inserted) {
      return AssetError(std::format("duplicate asset id {} in '{}' and '{}'",
                                    meta.result().id.toHex(), it->second, file.relativePath));
    }
    loadedMetas.emplace(file.relativePath, std::move(meta.result()));
  }

  // Second pass: build the next snapshot, writing `.meta.json` for newly discovered files.
  std::map<uint64_t, StoredEntry> nextById;
  std::map<std::string, uint64_t> nextIdByPath;

  for (const DiscoveredFile& file : discovered) {
    ParseResult<std::pair<uint64_t, uint64_t>> sizeAndHash =
        hashRegularFile(file.canonicalPath, limits_.maxFileBytes);
    if (sizeAndHash.hasError()) {
      return std::move(sizeAndHash.error());
    }

    StoredEntry entry;
    entry.record.relativePath = file.relativePath;
    entry.record.sizeBytes = sizeAndHash.result().first;
    entry.record.contentHash = sizeAndHash.result().second;

    if (const auto it = loadedMetas.find(file.relativePath); it != loadedMetas.end()) {
      entry.record.id = it->second.id;
      entry.record.type = it->second.type;
      entry.record.importSettings = it->second.importSettings;
      entry.metaHash = it->second.metaHash;
    } else {
      entry.record.id = allocateStableId(file.relativePath, claimedIds);
      entry.record.type = *file.inferredType;
      entry.record.importSettings = json::JsonValue::MakeObject();
      claimedIds.emplace(entry.record.id.value, file.relativePath);

      const std::filesystem::path metaPath = MetaPathFor(root_ / file.relativePath);
      ParseResult<uint64_t> writtenHash =
          writeMetaFile(metaPath, entry.record.id, entry.record.type, entry.record.importSettings);
      if (writtenHash.hasError()) {
        return std::move(writtenHash.error());
      }
      entry.metaHash = writtenHash.result();
    }

    nextIdByPath.emplace(entry.record.relativePath, entry.record.id.value);
    nextById.emplace(entry.record.id.value, std::move(entry));
  }

  // Diff against previous snapshot.
  std::vector<AssetChange> changes;
  for (const auto& [idVal, prev] : byId_) {
    if (!nextById.contains(idVal)) {
      changes.push_back(AssetChange{
          .kind = AssetChangeKind::Removed,
          .id = prev.record.id,
          .type = prev.record.type,
          .relativePath = prev.record.relativePath,
      });
    }
  }
  for (const auto& [idVal, cur] : nextById) {
    const auto prevIt = byId_.find(idVal);
    if (prevIt == byId_.end()) {
      changes.push_back(AssetChange{
          .kind = AssetChangeKind::Added,
          .id = cur.record.id,
          .type = cur.record.type,
          .relativePath = cur.record.relativePath,
      });
    } else if (prevIt->second.record.relativePath != cur.record.relativePath) {
      changes.push_back(AssetChange{
          .kind = AssetChangeKind::Moved,
          .id = cur.record.id,
          .type = cur.record.type,
          .relativePath = cur.record.relativePath,
          .previousRelativePath = prevIt->second.record.relativePath,
      });
      if (prevIt->second.record.contentHash != cur.record.contentHash ||
          prevIt->second.metaHash != cur.metaHash) {
        changes.push_back(AssetChange{
            .kind = AssetChangeKind::Modified,
            .id = cur.record.id,
            .type = cur.record.type,
            .relativePath = cur.record.relativePath,
        });
      }
    } else if (prevIt->second.record.contentHash != cur.record.contentHash ||
               prevIt->second.metaHash != cur.metaHash ||
               prevIt->second.record.type != cur.record.type) {
      changes.push_back(AssetChange{
          .kind = AssetChangeKind::Modified,
          .id = cur.record.id,
          .type = cur.record.type,
          .relativePath = cur.record.relativePath,
      });
    }
  }

  byId_ = std::move(nextById);
  idByPath_ = std::move(nextIdByPath);

  notifyListeners(changes);
  return changes;
}

ParseResult<AssetRecord> AssetDatabase::importFile(std::string_view relativePath,
                                                   std::optional<AssetType> explicitType) {
  ParseResult<std::string> normalized = normalizeRelativePath(relativePath);
  if (normalized.hasError()) {
    return std::move(normalized.error());
  }
  if (EndsWith(ToLowerAscii(normalized.result()), kMetaSuffix)) {
    return AssetError("cannot import a .meta.json sidecar file as an asset");
  }
  ParseResult<std::filesystem::path> canonical = resolvePath(normalized.result());
  if (canonical.hasError()) {
    return std::move(canonical.error());
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(canonical.result(), ec) || ec) {
    return AssetError("asset path is not a regular file");
  }

  ParseResult<std::pair<uint64_t, uint64_t>> sizeAndHash =
      hashRegularFile(canonical.result(), limits_.maxFileBytes);
  if (sizeAndHash.hasError()) {
    return std::move(sizeAndHash.error());
  }

  const std::filesystem::path metaPath = MetaPathFor(root_ / normalized.result());
  const bool hasMeta = std::filesystem::exists(metaPath, ec) && !ec;

  StoredEntry entry;
  entry.record.relativePath = normalized.result();
  entry.record.sizeBytes = sizeAndHash.result().first;
  entry.record.contentHash = sizeAndHash.result().second;

  if (hasMeta) {
    ParseResult<MetaData> meta = loadMetaFile(metaPath);
    if (meta.hasError()) {
      return std::move(meta.error());
    }
    if (const auto existingIt = byId_.find(meta.result().id.value);
        existingIt != byId_.end() &&
        existingIt->second.record.relativePath != normalized.result()) {
      return AssetError(std::format("asset id {} is already used by '{}'", meta.result().id.toHex(),
                                    existingIt->second.record.relativePath));
    }
    entry.record.id = meta.result().id;
    entry.record.type = explicitType.value_or(meta.result().type);
    entry.record.importSettings = meta.result().importSettings;
    if (explicitType.has_value() && *explicitType != meta.result().type) {
      ParseResult<uint64_t> writtenHash =
          writeMetaFile(metaPath, entry.record.id, entry.record.type, entry.record.importSettings);
      if (writtenHash.hasError()) {
        return std::move(writtenHash.error());
      }
      entry.metaHash = writtenHash.result();
    } else {
      entry.metaHash = meta.result().metaHash;
    }
  } else {
    const std::optional<AssetType> type =
        explicitType.has_value() ? explicitType : InferAssetTypeFromPath(normalized.result());
    if (!type.has_value()) {
      return AssetError(std::format("cannot infer asset type for '{}'", normalized.result()));
    }
    if (!idByPath_.contains(normalized.result()) && byId_.size() >= limits_.maxAssets) {
      return AssetError("project exceeds maximum tracked asset count");
    }
    std::map<uint64_t, std::string> emptyUsed;
    entry.record.id = allocateStableId(normalized.result(), emptyUsed);
    entry.record.type = *type;
    entry.record.importSettings = json::JsonValue::MakeObject();
    ParseResult<uint64_t> writtenHash =
        writeMetaFile(metaPath, entry.record.id, entry.record.type, entry.record.importSettings);
    if (writtenHash.hasError()) {
      return std::move(writtenHash.error());
    }
    entry.metaHash = writtenHash.result();
  }

  std::vector<AssetChange> changes;
  const auto prevIt = byId_.find(entry.record.id.value);
  if (prevIt == byId_.end()) {
    changes.push_back(AssetChange{
        .kind = AssetChangeKind::Added,
        .id = entry.record.id,
        .type = entry.record.type,
        .relativePath = entry.record.relativePath,
    });
  } else if (prevIt->second.record.contentHash != entry.record.contentHash ||
             prevIt->second.metaHash != entry.metaHash ||
             prevIt->second.record.type != entry.record.type) {
    changes.push_back(AssetChange{
        .kind = AssetChangeKind::Modified,
        .id = entry.record.id,
        .type = entry.record.type,
        .relativePath = entry.record.relativePath,
    });
  }

  const AssetRecord result = entry.record;
  if (const auto oldPathIt = idByPath_.find(entry.record.relativePath);
      oldPathIt != idByPath_.end() && oldPathIt->second != entry.record.id.value) {
    byId_.erase(oldPathIt->second);
  }
  idByPath_[entry.record.relativePath] = entry.record.id.value;
  byId_[entry.record.id.value] = std::move(entry);
  notifyListeners(changes);
  return result;
}

bool AssetDatabase::forget(AssetId id) {
  const auto it = byId_.find(id.value);
  if (it == byId_.end()) {
    return false;
  }
  const AssetChange change{
      .kind = AssetChangeKind::Removed,
      .id = it->second.record.id,
      .type = it->second.record.type,
      .relativePath = it->second.record.relativePath,
  };
  idByPath_.erase(it->second.record.relativePath);
  byId_.erase(it);
  notifyListeners({change});
  return true;
}

std::optional<AssetRecord> AssetDatabase::findById(AssetId id) const {
  const auto it = byId_.find(id.value);
  if (it == byId_.end()) {
    return std::nullopt;
  }
  return it->second.record;
}

std::optional<AssetRecord> AssetDatabase::findByPath(std::string_view relativePath) const {
  ParseResult<std::string> normalized = normalizeRelativePath(relativePath);
  if (normalized.hasError()) {
    return std::nullopt;
  }
  const auto it = idByPath_.find(normalized.result());
  if (it == idByPath_.end()) {
    return std::nullopt;
  }
  return byId_.at(it->second).record;
}

std::vector<AssetRecord> AssetDatabase::listByType(AssetType type) const {
  std::vector<AssetRecord> result;
  for (const auto& [path, idVal] : idByPath_) {
    const AssetRecord& rec = byId_.at(idVal).record;
    if (rec.type == type) {
      result.push_back(rec);
    }
  }
  return result;
}

std::vector<AssetRecord> AssetDatabase::allAssets() const {
  std::vector<AssetRecord> result;
  result.reserve(idByPath_.size());
  for (const auto& [path, idVal] : idByPath_) {
    result.push_back(byId_.at(idVal).record);
  }
  return result;
}

ParseResult<std::string> AssetDatabase::readBytes(AssetId id) const {
  const auto it = byId_.find(id.value);
  if (it == byId_.end()) {
    return AssetError("unknown asset id");
  }
  return readBytesByPath(it->second.record.relativePath);
}

ParseResult<std::string> AssetDatabase::readBytesByPath(std::string_view relativePath) const {
  ParseResult<std::filesystem::path> canonical = resolvePath(relativePath);
  if (canonical.hasError()) {
    return std::move(canonical.error());
  }
  return ReadFileBounded(canonical.result(), limits_.maxFileBytes);
}

uint64_t AssetDatabase::addChangeListener(AssetChangeListener listener) {
  const uint64_t id = nextListenerId_++;
  listeners_.emplace(id, std::move(listener));
  return id;
}

void AssetDatabase::removeChangeListener(uint64_t listenerId) {
  listeners_.erase(listenerId);
}

}  // namespace donner::engine
