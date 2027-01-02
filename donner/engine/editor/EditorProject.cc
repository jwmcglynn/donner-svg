#include "donner/engine/editor/EditorProject.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>

#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonSerializer.h"

namespace donner::engine {

namespace {

uint64_t Fnv1a64(std::string_view bytes, uint64_t seed = 14695981039346656037ull) {
  uint64_t hash = seed;
  for (unsigned char c : bytes) {
    hash ^= static_cast<uint64_t>(c);
    hash *= 1099511628211ull;
  }
  return hash;
}

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  if (needle.size() > haystack.size()) {
    return false;
  }
  for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    bool match = true;
    for (size_t j = 0; j < needle.size(); ++j) {
      const auto a = static_cast<unsigned char>(haystack[i + j]);
      const auto b = static_cast<unsigned char>(needle[j]);
      if (std::tolower(a) != std::tolower(b)) {
        match = false;
        break;
      }
    }
    if (match) {
      return true;
    }
  }
  return false;
}

bool IsMetaSidecar(std::string_view name) {
  constexpr std::string_view kSuffix = ".meta.json";
  return name.size() > kSuffix.size() && name.substr(name.size() - kSuffix.size()) == kSuffix;
}

EditorResult<std::string> ReadBoundedFile(const std::filesystem::path& path, size_t maxBytes) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "File does not exist or is not regular"});
  }
  const uintmax_t fileSize = std::filesystem::file_size(path, ec);
  if (ec) {
    return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to stat file"});
  }
  if (fileSize > maxBytes) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "File exceeds size limit"});
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to open file for reading"});
  }
  std::string buffer(static_cast<size_t>(fileSize), '\0');
  if (fileSize > 0) {
    in.read(buffer.data(), static_cast<std::streamsize>(fileSize));
    if (!in || static_cast<uintmax_t>(in.gcount()) != fileSize) {
      return Unexpected(EditorError{EditorErrorCode::IoError, "Short read while reading file"});
    }
  }
  return buffer;
}

EditorStatus WriteFileAtomic(const std::filesystem::path& path, std::string_view bytes) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return Unexpected(
          EditorError{EditorErrorCode::IoError, "Failed to create parent directories"});
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to open file for writing"});
  }
  if (!bytes.empty()) {
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
      return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to write file bytes"});
    }
  }
  out.flush();
  if (!out) {
    return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to flush written file"});
  }
  return {};
}

}  // namespace

EditorProject::EditorProject(std::filesystem::path canonicalRoot, EditorProjectLimits limits)
    : root_(std::move(canonicalRoot)), limits_(limits) {}

EditorResult<EditorProject> EditorProject::Open(const std::filesystem::path& projectRoot,
                                                const EditorProjectLimits& limits) {
  std::error_code ec;
  if (!std::filesystem::exists(projectRoot, ec) ||
      !std::filesystem::is_directory(projectRoot, ec) || ec) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "Project root directory does not exist"});
  }
  const std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(projectRoot, ec);
  if (ec || canonicalRoot.empty()) {
    return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to canonicalize project root"});
  }
  EditorProject project(canonicalRoot, limits);
  if (auto res = project.refresh(); !res.has_value()) {
    return Unexpected(std::move(res).error());
  }
  return project;
}

std::filesystem::path EditorProject::MetaPathFor(const std::filesystem::path& assetPath) {
  std::filesystem::path meta = assetPath;
  meta += ".meta.json";
  return meta;
}

EditorResult<std::string> EditorProject::normalizeRelativePath(
    std::string_view relativePath) const {
  if (relativePath.empty()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Relative path is empty"});
  }
  if (relativePath.size() > limits_.maxPathLength) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Relative path exceeds limit"});
  }
  if (relativePath.find("://") != std::string_view::npos || relativePath.front() == '/' ||
      relativePath.front() == '\\' || relativePath.find('\0') != std::string_view::npos) {
    return Unexpected(EditorError{EditorErrorCode::PathEscape, "Absolute or scheme path refused"});
  }

  std::vector<std::string> segments;
  size_t pos = 0;
  while (pos < relativePath.size()) {
    size_t next = relativePath.find_first_of("/\\", pos);
    if (next == std::string_view::npos) {
      next = relativePath.size();
    }
    const std::string_view seg = relativePath.substr(pos, next - pos);
    if (seg == "..") {
      return Unexpected(EditorError{EditorErrorCode::PathEscape, "Parent traversal '..' refused"});
    }
    if (!seg.empty() && seg != ".") {
      segments.emplace_back(seg);
    }
    pos = next + 1u;
  }

  if (segments.empty()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Relative path has no file"});
  }

  std::string normalized;
  for (size_t i = 0; i < segments.size(); ++i) {
    if (i > 0) {
      normalized.push_back('/');
    }
    normalized += segments[i];
  }
  return normalized;
}

bool EditorProject::isInsideRoot(const std::filesystem::path& candidate) const {
  auto rootIt = root_.begin();
  auto candIt = candidate.begin();
  for (; rootIt != root_.end(); ++rootIt, ++candIt) {
    if (candIt == candidate.end() || *rootIt != *candIt) {
      return false;
    }
  }
  return true;
}

EditorResult<std::filesystem::path> EditorProject::resolvePath(std::string_view relativePath,
                                                               bool mustExist) const {
  auto norm = normalizeRelativePath(relativePath);
  if (!norm.has_value()) {
    return Unexpected(std::move(norm).error());
  }
  const std::filesystem::path combined = root_ / *norm;
  std::error_code ec;
  std::filesystem::path canonical;
  if (mustExist) {
    if (!std::filesystem::exists(combined, ec) || ec) {
      return Unexpected(EditorError{EditorErrorCode::NotFound, "Asset path not found: " + *norm});
    }
    canonical = std::filesystem::canonical(combined, ec);
  } else {
    canonical = std::filesystem::weakly_canonical(combined, ec);
  }
  if (ec || !isInsideRoot(canonical)) {
    return Unexpected(
        EditorError{EditorErrorCode::PathEscape, "Resolved path escapes project root"});
  }
  return canonical;
}

EditorStatus EditorProject::writeMetaSidecar(const std::filesystem::path& metaPath,
                                             EditorAssetId id, EditorAssetType type,
                                             const json::JsonValue& settings) const {
  json::JsonValue root = json::JsonValue::MakeObject();
  root.set("version", json::JsonValue(static_cast<uint64_t>(kMetaVersion)));
  root.set("id", json::JsonValue(id.toHex()));
  root.set("type", json::JsonValue(std::string(EditorAssetTypeName(type))));
  if (settings.isObject()) {
    root.set("importSettings", settings);
  }
  json::JsonSerializeOptions opts;
  opts.indent = 2;
  opts.sortObjectKeys = true;
  return WriteFileAtomic(metaPath, json::SerializeJson(root, opts));
}

EditorResult<EditorAssetRecord> EditorProject::indexSingleFile(
    const std::string& normalizedRelPath, const std::filesystem::path& canonicalPath,
    std::optional<EditorAssetType> explicitType) {
  auto bytes = ReadBoundedFile(canonicalPath, limits_.maxFileBytes);
  if (!bytes.has_value()) {
    return Unexpected(std::move(bytes).error());
  }

  const std::filesystem::path metaPath = MetaPathFor(canonicalPath);
  std::error_code ec;
  EditorAssetId id;
  EditorAssetType type = EditorAssetType::Svg;
  json::JsonValue importSettings;

  if (std::filesystem::exists(metaPath, ec) && !ec) {
    auto metaBytes = ReadBoundedFile(metaPath, limits_.maxMetaBytes);
    if (!metaBytes.has_value()) {
      return Unexpected(std::move(metaBytes).error());
    }
    json::JsonLimits jLimits;
    jLimits.maxBytes = limits_.maxMetaBytes;
    jLimits.duplicateKeys = json::DuplicateKeyPolicy::Reject;
    const json::JsonResult parsed = json::ParseJson(*metaBytes, jLimits);
    if (const auto* err = std::get_if<json::JsonError>(&parsed)) {
      return Unexpected(
          EditorError{EditorErrorCode::ParseError, "Invalid .meta.json: " + err->message});
    }
    const json::JsonValue& metaObj = std::get<json::JsonValue>(parsed);
    const auto* idVal = metaObj.find("id");
    const auto* typeVal = metaObj.find("type");
    if (idVal == nullptr || !idVal->isString() || typeVal == nullptr || !typeVal->isString()) {
      return Unexpected(
          EditorError{EditorErrorCode::ParseError, ".meta.json missing string id or type"});
    }
    const auto parsedId = EditorAssetId::FromHex(*idVal->asString());
    const auto parsedType = ParseEditorAssetType(*typeVal->asString());
    if (!parsedId.has_value() || !parsedType.has_value()) {
      return Unexpected(
          EditorError{EditorErrorCode::ParseError, ".meta.json has invalid id or type"});
    }
    id = *parsedId;
    type = explicitType.value_or(*parsedType);
    if (const auto* imp = metaObj.find("importSettings")) {
      importSettings = *imp;
    }
  } else {
    const auto inferred =
        explicitType.has_value() ? explicitType : InferEditorAssetType(normalizedRelPath);
    if (!inferred.has_value()) {
      return Unexpected(
          EditorError{EditorErrorCode::InvalidArgument, "Unrecognized asset extension"});
    }
    type = *inferred;
    uint64_t candidate = Fnv1a64(normalizedRelPath);
    if (candidate == 0) {
      candidate = 1;
    }
    while (byId_.count(candidate) > 0) {
      candidate = Fnv1a64("salt", candidate);
      if (candidate == 0) {
        candidate = 1;
      }
    }
    id = EditorAssetId{candidate};
    if (auto status = writeMetaSidecar(metaPath, id, type, importSettings); !status.has_value()) {
      return Unexpected(std::move(status).error());
    }
  }

  EditorAssetRecord record;
  record.id = id;
  record.type = type;
  record.relativePath = normalizedRelPath;
  record.sizeBytes = bytes->size();
  record.contentHash = Fnv1a64(*bytes);
  record.importSettings = std::move(importSettings);
  return record;
}

EditorResult<std::vector<EditorAssetChange>> EditorProject::refresh() {
  std::map<uint64_t, EditorAssetRecord> nextById;
  std::map<std::string, uint64_t> nextIdByPath;

  struct WalkFrame {
    std::filesystem::path dir;
    size_t depth = 0;
  };
  std::vector<WalkFrame> stack;
  stack.push_back(WalkFrame{root_, 0u});

  while (!stack.empty()) {
    WalkFrame frame = std::move(stack.back());
    stack.pop_back();
    if (frame.depth > limits_.maxScanDepth) {
      return Unexpected(
          EditorError{EditorErrorCode::LimitExceeded, "Project directory depth exceeds limit"});
    }

    std::error_code ec;
    std::vector<std::filesystem::directory_entry> entries;
    for (const auto& entry : std::filesystem::directory_iterator(frame.dir, ec)) {
      entries.push_back(entry);
    }
    if (ec) {
      return Unexpected(EditorError{EditorErrorCode::IoError, "Failed to iterate project dir"});
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
      return a.path().filename() < b.path().filename();
    });

    for (const auto& entry : entries) {
      const std::string filename = entry.path().filename().string();
      if (filename.empty() || filename.front() == '.') {
        continue;
      }
      std::error_code statusEc;
      const auto symStatus = entry.symlink_status(statusEc);
      if (statusEc) {
        continue;
      }
      const std::filesystem::path canonical = std::filesystem::canonical(entry.path(), statusEc);
      if (statusEc || !isInsideRoot(canonical)) {
        return Unexpected(
            EditorError{EditorErrorCode::PathEscape, "Symlink escapes project root: " + filename});
      }
      if (std::filesystem::is_directory(canonical, statusEc)) {
        if (!std::filesystem::is_symlink(symStatus)) {
          stack.push_back(WalkFrame{canonical, frame.depth + 1u});
        }
        continue;
      }
      if (!std::filesystem::is_regular_file(canonical, statusEc) || IsMetaSidecar(filename)) {
        continue;
      }
      const std::string relPath =
          std::filesystem::relative(canonical, root_, statusEc).generic_string();
      if (statusEc || !InferEditorAssetType(relPath).has_value()) {
        continue;
      }
      if (nextById.size() >= limits_.maxAssets) {
        return Unexpected(
            EditorError{EditorErrorCode::LimitExceeded, "Project asset count exceeds limit"});
      }
      auto indexed = indexSingleFile(relPath, canonical, std::nullopt);
      if (!indexed.has_value()) {
        return Unexpected(std::move(indexed).error());
      }
      if (!nextById.emplace(indexed->id.value, *indexed).second) {
        return Unexpected(EditorError{EditorErrorCode::AlreadyExists,
                                      "Duplicate asset ID in project: " + indexed->id.toHex()});
      }
      nextIdByPath[indexed->relativePath] = indexed->id.value;
    }
  }

  std::vector<EditorAssetChange> changes;
  for (const auto& [idVal, record] : nextById) {
    const auto oldIt = byId_.find(idVal);
    if (oldIt == byId_.end()) {
      changes.push_back(EditorAssetChange{EditorAssetChangeKind::Added, record.id, record.type,
                                          record.relativePath});
    } else if (oldIt->second.contentHash != record.contentHash ||
               oldIt->second.relativePath != record.relativePath) {
      changes.push_back(EditorAssetChange{EditorAssetChangeKind::Modified, record.id, record.type,
                                          record.relativePath});
    }
  }
  for (const auto& [idVal, oldRecord] : byId_) {
    if (nextById.find(idVal) == nextById.end()) {
      changes.push_back(EditorAssetChange{EditorAssetChangeKind::Removed, oldRecord.id,
                                          oldRecord.type, oldRecord.relativePath});
    }
  }

  byId_ = std::move(nextById);
  idByPath_ = std::move(nextIdByPath);
  if (!changes.empty()) {
    notifyListeners(changes);
  }
  return changes;
}

EditorResult<EditorAssetRecord> EditorProject::importAssetBytes(
    std::string_view relativePath, std::string_view bytes,
    std::optional<EditorAssetType> explicitType) {
  if (bytes.size() > limits_.maxFileBytes) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Imported asset exceeds maxFileBytes"});
  }
  auto norm = normalizeRelativePath(relativePath);
  if (!norm.has_value()) {
    return Unexpected(std::move(norm).error());
  }
  auto target = resolvePath(*norm, /*mustExist=*/false);
  if (!target.has_value()) {
    return Unexpected(std::move(target).error());
  }
  if (auto writeStatus = WriteFileAtomic(*target, bytes); !writeStatus.has_value()) {
    return Unexpected(std::move(writeStatus).error());
  }
  std::error_code ec;
  const std::filesystem::path canonical = std::filesystem::canonical(*target, ec);
  if (ec || !isInsideRoot(canonical)) {
    return Unexpected(EditorError{EditorErrorCode::PathEscape, "Imported file escaped project"});
  }
  auto indexed = indexSingleFile(*norm, canonical, explicitType);
  if (!indexed.has_value()) {
    return Unexpected(std::move(indexed).error());
  }
  const bool existed = byId_.count(indexed->id.value) > 0;
  byId_[indexed->id.value] = *indexed;
  idByPath_[indexed->relativePath] = indexed->id.value;
  notifyListeners(
      {EditorAssetChange{existed ? EditorAssetChangeKind::Modified : EditorAssetChangeKind::Added,
                         indexed->id, indexed->type, indexed->relativePath}});
  return *indexed;
}

EditorResult<EditorAssetRecord> EditorProject::importExternalFile(
    const std::filesystem::path& externalFilePath, std::string_view targetFolder,
    std::optional<EditorAssetType> explicitType) {
  auto bytes = ReadBoundedFile(externalFilePath, limits_.maxFileBytes);
  if (!bytes.has_value()) {
    return Unexpected(std::move(bytes).error());
  }
  const std::string filename = externalFilePath.filename().string();
  if (filename.empty()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "External path has no name"});
  }
  std::string relPath =
      targetFolder.empty() ? filename : (std::string(targetFolder) + "/" + filename);
  return importAssetBytes(relPath, *bytes, explicitType);
}

EditorStatus EditorProject::writeAssetBytes(std::string_view relativePath, std::string_view bytes) {
  if (bytes.size() > limits_.maxFileBytes) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Asset write exceeds maxFileBytes"});
  }
  auto norm = normalizeRelativePath(relativePath);
  if (!norm.has_value()) {
    return Unexpected(std::move(norm).error());
  }
  auto target = resolvePath(*norm, /*mustExist=*/false);
  if (!target.has_value()) {
    return Unexpected(std::move(target).error());
  }
  if (auto status = WriteFileAtomic(*target, bytes); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }
  const auto existing = idByPath_.find(*norm);
  if (existing != idByPath_.end()) {
    EditorAssetRecord& rec = byId_[existing->second];
    rec.sizeBytes = bytes.size();
    rec.contentHash = Fnv1a64(bytes);
    notifyListeners(
        {EditorAssetChange{EditorAssetChangeKind::Modified, rec.id, rec.type, rec.relativePath}});
  } else if (InferEditorAssetType(*norm).has_value()) {
    auto indexed = indexSingleFile(*norm, *target, std::nullopt);
    if (indexed.has_value()) {
      byId_[indexed->id.value] = *indexed;
      idByPath_[indexed->relativePath] = indexed->id.value;
      notifyListeners({EditorAssetChange{EditorAssetChangeKind::Added, indexed->id, indexed->type,
                                         indexed->relativePath}});
    }
  }
  return {};
}

EditorResult<std::string> EditorProject::readAssetBytes(std::string_view relativePath) const {
  auto resolved = resolvePath(relativePath, /*mustExist=*/true);
  if (!resolved.has_value()) {
    return Unexpected(std::move(resolved).error());
  }
  return ReadBoundedFile(*resolved, limits_.maxFileBytes);
}

EditorResult<std::string> EditorProject::readAssetBytes(EditorAssetId id) const {
  const auto it = byId_.find(id.value);
  if (it == byId_.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Asset ID not found"});
  }
  return readAssetBytes(it->second.relativePath);
}

std::optional<EditorAssetRecord> EditorProject::findById(EditorAssetId id) const {
  const auto it = byId_.find(id.value);
  if (it == byId_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<EditorAssetRecord> EditorProject::findByPath(std::string_view relativePath) const {
  auto norm = normalizeRelativePath(relativePath);
  if (!norm.has_value()) {
    return std::nullopt;
  }
  const auto it = idByPath_.find(*norm);
  if (it == idByPath_.end()) {
    return std::nullopt;
  }
  return byId_.at(it->second);
}

std::vector<EditorAssetRecord> EditorProject::allAssets() const {
  std::vector<EditorAssetRecord> out;
  out.reserve(idByPath_.size());
  for (const auto& [path, idVal] : idByPath_) {
    (void)path;
    out.push_back(byId_.at(idVal));
  }
  return out;
}

std::vector<EditorAssetRecord> EditorProject::queryAssets(
    std::string_view folderPrefix, std::string_view searchQuery,
    std::optional<EditorAssetType> typeFilter) const {
  std::vector<EditorAssetRecord> out;
  std::string normalizedPrefix(folderPrefix);
  while (!normalizedPrefix.empty() && normalizedPrefix.back() == '/') {
    normalizedPrefix.pop_back();
  }
  for (const auto& [path, idVal] : idByPath_) {
    const EditorAssetRecord& record = byId_.at(idVal);
    if (typeFilter.has_value() && record.type != *typeFilter) {
      continue;
    }
    if (!normalizedPrefix.empty()) {
      if (path.size() <= normalizedPrefix.size() ||
          path.compare(0, normalizedPrefix.size(), normalizedPrefix) != 0 ||
          path[normalizedPrefix.size()] != '/') {
        continue;
      }
    }
    if (!searchQuery.empty() && !ContainsCaseInsensitive(path, searchQuery)) {
      continue;
    }
    out.push_back(record);
  }
  return out;
}

std::vector<std::string> EditorProject::folders() const {
  std::set<std::string> dirs;
  dirs.insert("");
  for (const auto& [path, idVal] : idByPath_) {
    (void)idVal;
    size_t slash = path.find('/');
    while (slash != std::string::npos) {
      dirs.insert(path.substr(0, slash));
      slash = path.find('/', slash + 1u);
    }
  }
  return std::vector<std::string>(dirs.begin(), dirs.end());
}

uint64_t EditorProject::addChangeListener(EditorAssetChangeListener listener) {
  const uint64_t id = nextListenerId_++;
  listeners_.emplace(id, std::move(listener));
  return id;
}

void EditorProject::removeChangeListener(uint64_t listenerId) {
  listeners_.erase(listenerId);
}

void EditorProject::notifyListeners(const std::vector<EditorAssetChange>& changes) {
  std::vector<EditorAssetChangeListener> copy;
  copy.reserve(listeners_.size());
  for (const auto& [id, fn] : listeners_) {
    (void)id;
    copy.push_back(fn);
  }
  for (const auto& fn : copy) {
    if (fn) {
      fn(changes);
    }
  }
}

}  // namespace donner::engine
