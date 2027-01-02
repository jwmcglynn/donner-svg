#pragma once
/// @file
/// Project folder and asset catalog interface for the Donner Engine editor, compatible with
/// `donner/engine/assets/AssetDatabase` sidecar `.meta.json` files.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/engine/editor/EditorTypes.h"

namespace donner::engine {

/// Resource limits enforced by \ref EditorProject.
struct EditorProjectLimits {
  size_t maxAssets = 65536u;                  //!< Maximum assets indexed in one project.
  size_t maxScanDepth = 32u;                  //!< Maximum directory depth scanned under root.
  size_t maxFileBytes = 64u * 1024u * 1024u;  //!< Maximum bytes read from a single asset.
  size_t maxMetaBytes = 64u * 1024u;          //!< Maximum bytes read from one `.meta.json` file.
  size_t maxPathLength = 1024u;               //!< Maximum relative path length in bytes.
};

/// Change notification kind for project assets.
enum class EditorAssetChangeKind : uint8_t {
  Added,
  Modified,
  Removed,
};

/// One asset change notification emitted by \ref EditorProject.
struct EditorAssetChange {
  EditorAssetChangeKind kind = EditorAssetChangeKind::Added;
  EditorAssetId id;
  EditorAssetType type = EditorAssetType::Svg;
  std::string relativePath;

  /// Equality operator.
  bool operator==(const EditorAssetChange&) const = default;
};

/// Callback invoked when project assets are added, modified, or removed.
using EditorAssetChangeListener =
    std::function<void(const std::vector<EditorAssetChange>& changes)>;

/**
 * Project folder container managing safe path confinement, `.meta.json` stable asset IDs,
 * bounded file I/O, folder listing, search, and asset import.
 */
class EditorProject {
public:
  /// Sidecar metadata schema version.
  static constexpr uint32_t kMetaVersion = 1;

  /**
   * Opens an existing project directory on disk and performs an initial scan.
   *
   * @param projectRoot Existing directory path.
   * @param limits Resource limits.
   */
  static EditorResult<EditorProject> Open(const std::filesystem::path& projectRoot,
                                          const EditorProjectLimits& limits = {});

  /// Canonical root path on disk.
  const std::filesystem::path& root() const UTILS_LIFETIME_BOUND { return root_; }

  /// Rescans the project folder, generating `.meta.json` for new assets and notifying listeners.
  EditorResult<std::vector<EditorAssetChange>> refresh();

  /// Imports raw bytes into \p relativePath inside the project, creating parent directories and
  /// sidecar `.meta.json`.
  EditorResult<EditorAssetRecord> importAssetBytes(
      std::string_view relativePath, std::string_view bytes,
      std::optional<EditorAssetType> explicitType = std::nullopt);

  /// Imports an external regular file by copying its bounded contents into \p targetFolder.
  EditorResult<EditorAssetRecord> importExternalFile(
      const std::filesystem::path& externalFilePath, std::string_view targetFolder = "",
      std::optional<EditorAssetType> explicitType = std::nullopt);

  /// Overwrites an existing or new project file with \p bytes and updates its content hash and
  /// notifies change listeners.
  EditorStatus writeAssetBytes(std::string_view relativePath, std::string_view bytes);

  /// Reads an asset's bytes by project-relative path, checking containment and size limits first.
  EditorResult<std::string> readAssetBytes(std::string_view relativePath) const;

  /// Reads an asset's bytes by stable ID.
  EditorResult<std::string> readAssetBytes(EditorAssetId id) const;

  /// Validates and resolves a project-relative path strictly inside \ref root.
  EditorResult<std::filesystem::path> resolvePath(std::string_view relativePath,
                                                  bool mustExist = true) const;

  /// Looks up an asset by stable ID.
  std::optional<EditorAssetRecord> findById(EditorAssetId id) const;

  /// Looks up an asset by normalized relative path.
  std::optional<EditorAssetRecord> findByPath(std::string_view relativePath) const;

  /// Lists all indexed assets in sorted relative path order.
  std::vector<EditorAssetRecord> allAssets() const;

  /// Lists assets filtered by optional folder prefix, case-insensitive substring query, and type.
  std::vector<EditorAssetRecord> queryAssets(
      std::string_view folderPrefix = "", std::string_view searchQuery = "",
      std::optional<EditorAssetType> typeFilter = std::nullopt) const;

  /// Lists sorted relative folder paths present in the project (including `""` for root).
  std::vector<std::string> folders() const;

  /// Subscribes to asset change notifications.
  uint64_t addChangeListener(EditorAssetChangeListener listener);

  /// Unsubscribes a listener by handle.
  void removeChangeListener(uint64_t listenerId);

  /// Sidecar metadata path (`<asset>.meta.json`) for \p assetPath.
  static std::filesystem::path MetaPathFor(const std::filesystem::path& assetPath);

private:
  EditorProject(std::filesystem::path canonicalRoot, EditorProjectLimits limits);

  EditorResult<std::string> normalizeRelativePath(std::string_view relativePath) const;
  bool isInsideRoot(const std::filesystem::path& candidate) const;
  EditorResult<EditorAssetRecord> indexSingleFile(const std::string& normalizedRelPath,
                                                  const std::filesystem::path& canonicalPath,
                                                  std::optional<EditorAssetType> explicitType);
  EditorStatus writeMetaSidecar(const std::filesystem::path& metaPath, EditorAssetId id,
                                EditorAssetType type, const json::JsonValue& settings) const;
  void notifyListeners(const std::vector<EditorAssetChange>& changes);

  std::filesystem::path root_;
  EditorProjectLimits limits_;
  std::map<uint64_t, EditorAssetRecord> byId_;
  std::map<std::string, uint64_t> idByPath_;
  std::map<uint64_t, EditorAssetChangeListener> listeners_;
  uint64_t nextListenerId_ = 1;
};

}  // namespace donner::engine
