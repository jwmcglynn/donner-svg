#pragma once
/// @file
/// Project-scoped asset database with stable IDs in `.meta.json` sidecar files and change notices.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseResult.h"
#include "donner/base/Utils.h"
#include "donner/base/json/JsonValue.h"

namespace donner::engine {

/// Supported asset categories tracked by \ref AssetDatabase.
enum class AssetType : uint8_t {
  Svg,        //!< SVG artwork or vector sprite sheet.
  Gltf,       //!< 3D glTF / GLB model.
  Audio,      //!< Sound effect or music file.
  Rig,        //!< 2D or 3D skeletal rig.
  Particles,  //!< Particle emitter definition.
  Scene,      //!< 2D SVG or 3D JSON scene.
  Prefab,     //!< Reusable entity prefab.
};

/// Output as the lowercase asset type name.
std::ostream& operator<<(std::ostream& os, AssetType type);

/// Canonical lowercase name of \p type (for `.meta.json` and logs).
std::string_view AssetTypeName(AssetType type);

/// Parses a canonical lowercase asset type name.
std::optional<AssetType> ParseAssetType(std::string_view name);

/// Infers an asset type from a relative filename's extension(s), if recognized.
std::optional<AssetType> InferAssetTypeFromPath(std::string_view relativePath);

/// Stable 64-bit asset identifier persisted in `<asset>.meta.json`. Zero is invalid.
struct AssetId {
  uint64_t value = 0;  //!< Numeric identifier.

  /// True for a non-zero ID.
  bool isValid() const { return value != 0; }

  /// Canonical 16-character lowercase hexadecimal string.
  std::string toHex() const;

  /// Parses a 16-character lowercase or uppercase hexadecimal ID (refuses zero).
  static std::optional<AssetId> FromHex(std::string_view hex);

  /// Ordering.
  auto operator<=>(const AssetId&) const = default;
  /// Equality.
  bool operator==(const AssetId&) const = default;

  /// Output as 16-character hex.
  friend std::ostream& operator<<(std::ostream& os, const AssetId& id) { return os << id.toHex(); }
};

/// Resource limits enforced by \ref AssetDatabase.
struct AssetLimits {
  size_t maxAssets = 65536u;                  //!< Maximum tracked assets in one project.
  size_t maxScanDepth = 32u;                  //!< Maximum directory nesting depth under root.
  size_t maxFileBytes = 64u * 1024u * 1024u;  //!< Maximum bytes read from one asset file.
  size_t maxMetaBytes = 64u * 1024u;          //!< Maximum bytes read from one `.meta.json` file.
  size_t maxPathLength = 1024u;               //!< Maximum relative path length in bytes.
};

/// Metadata tracked for one imported asset.
struct AssetRecord {
  AssetId id;                       //!< Stable ID from `.meta.json`.
  AssetType type = AssetType::Svg;  //!< Asset category.
  std::string relativePath;         //!< Normalized forward-slash path under project root.
  uint64_t sizeBytes = 0;           //!< File size in bytes at last scan.
  uint64_t contentHash = 0;         //!< 64-bit content hash at last scan.
  json::JsonValue importSettings;   //!< Optional preserved `importSettings` JSON object.

  /// Equality.
  bool operator==(const AssetRecord&) const = default;
};

/// Kind of change observed by \ref AssetDatabase::refresh or mutations.
enum class AssetChangeKind : uint8_t {
  Added,     //!< A new asset appeared in the database.
  Modified,  //!< An existing asset's bytes or metadata changed.
  Removed,   //!< A previously tracked asset is no longer present.
  Moved,     //!< An asset kept its stable ID at a new relative path.
};

/// Output as the enumerator name.
std::ostream& operator<<(std::ostream& os, AssetChangeKind kind);

/// One asset change notification.
struct AssetChange {
  AssetChangeKind kind = AssetChangeKind::Added;  //!< What happened.
  AssetId id;                                     //!< Stable ID of the affected asset.
  AssetType type = AssetType::Svg;                //!< Asset type.
  std::string relativePath;                       //!< Current path (or last path if removed).
  std::string previousRelativePath;               //!< Former path when \ref kind is Moved.

  /// Equality.
  bool operator==(const AssetChange&) const = default;
};

/// Callback invoked when assets are added, modified, moved or removed.
using AssetChangeListener = std::function<void(const std::vector<AssetChange>& changes)>;

/**
 * Tracks all assets inside one project directory, assigning stable IDs stored in `.meta.json`
 * sidecar files alongside each asset.
 *
 * Every path operation is confined to the canonical project root; absolute paths, `..` traversal
 * and symlinks escaping the project root are refused.
 *
 * ```
 * ParseResult<AssetDatabase> maybeDb = AssetDatabase::Open(projectDir);
 * if (!maybeDb.hasError()) {
 *   AssetDatabase& db = maybeDb.result();
 *   db.refresh();
 *   if (auto rec = db.findByPath("sprites/hero.svg")) {
 *     auto bytes = db.readBytes(rec->id);
 *   }
 * }
 * ```
 */
class AssetDatabase {
public:
  /// Schema version stored in `.meta.json` sidecar files.
  static constexpr uint32_t kMetaVersion = 1;

  /**
   * Opens an asset database rooted at \p projectRoot without scanning yet.
   *
   * @param projectRoot Existing directory on disk.
   * @param limits Resource limits.
   */
  static ParseResult<AssetDatabase> Open(const std::filesystem::path& projectRoot,
                                         const AssetLimits& limits = {});

  /// Canonical path of the project root.
  const std::filesystem::path& root() const UTILS_LIFETIME_BOUND { return root_; }

  /**
   * Scans the project folder, creating `.meta.json` sidecar files for new recognized assets,
   * validating existing `.meta.json` files, detecting changes, and notifying listeners.
   *
   * @return List of observed changes, or an error if a `.meta.json` is malformed, IDs collide,
   *   a symlink escapes the project root, or limits are exceeded.
   */
  ParseResult<std::vector<AssetChange>> refresh();

  /**
   * Imports a single file inside the project folder, creating its `.meta.json` sidecar if absent.
   *
   * @param relativePath Project-relative path to an existing regular file.
   * @param explicitType Optional type override; inferred from the filename when omitted.
   */
  ParseResult<AssetRecord> importFile(std::string_view relativePath,
                                      std::optional<AssetType> explicitType = std::nullopt);

  /**
   * Removes an asset from the database index (does not delete files on disk) and notifies
   * listeners.
   *
   * @param id Asset ID to untrack.
   * @return True if the asset was present.
   */
  bool forget(AssetId id);

  /// Looks up an asset by stable ID.
  std::optional<AssetRecord> findById(AssetId id) const;

  /// Looks up an asset by project-relative path (refuses paths outside the project).
  std::optional<AssetRecord> findByPath(std::string_view relativePath) const;

  /// Lists all tracked assets of \p type in sorted path order.
  std::vector<AssetRecord> listByType(AssetType type) const;

  /// Lists all tracked assets in sorted path order.
  std::vector<AssetRecord> allAssets() const;

  /// Number of tracked assets.
  size_t size() const { return byId_.size(); }

  /**
   * Resolves a project-relative path to a canonical filesystem path strictly inside \ref root.
   *
   * Refuses empty paths, URL schemes, absolute paths, `..` traversal, missing files, and symlinks
   * whose canonical target lies outside \ref root.
   *
   * @param relativePath Project-relative path.
   */
  ParseResult<std::filesystem::path> resolvePath(std::string_view relativePath) const;

  /**
   * Reads the raw bytes of an asset by ID, enforcing \ref AssetLimits::maxFileBytes before
   * allocation and re-verifying project containment.
   *
   * @param id Asset ID.
   */
  ParseResult<std::string> readBytes(AssetId id) const;

  /**
   * Reads the raw bytes of a file by project-relative path, enforcing containment and size limits.
   *
   * @param relativePath Project-relative path.
   */
  ParseResult<std::string> readBytesByPath(std::string_view relativePath) const;

  /**
   * Subscribes to asset change notifications.
   *
   * @param listener Callback invoked on changes.
   * @return Subscription handle to pass to \ref removeChangeListener.
   */
  uint64_t addChangeListener(AssetChangeListener listener);

  /// Unsubscribes a previously registered listener.
  void removeChangeListener(uint64_t listenerId);

  /// Sidecar metadata path (`<path>.meta.json`) for a given asset path.
  static std::filesystem::path MetaPathFor(const std::filesystem::path& assetPath);

private:
  AssetDatabase(std::filesystem::path canonicalRoot, AssetLimits limits);

  struct MetaData {
    AssetId id;
    AssetType type = AssetType::Svg;
    json::JsonValue importSettings;
    uint64_t metaHash = 0;
  };

  struct StoredEntry {
    AssetRecord record;
    uint64_t metaHash = 0;
  };

  bool isInsideRoot(const std::filesystem::path& canonicalPath) const;
  ParseResult<std::string> normalizeRelativePath(std::string_view relativePath) const;
  ParseResult<std::pair<uint64_t, uint64_t>> hashRegularFile(
      const std::filesystem::path& canonicalPath, size_t maxBytes) const;
  ParseResult<MetaData> loadMetaFile(const std::filesystem::path& metaPath) const;
  ParseResult<uint64_t> writeMetaFile(const std::filesystem::path& metaPath, AssetId id,
                                      AssetType type, const json::JsonValue& importSettings) const;
  AssetId allocateStableId(std::string_view relativePath,
                           const std::map<uint64_t, std::string>& usedIds) const;
  void notifyListeners(const std::vector<AssetChange>& changes);

  std::filesystem::path root_;
  AssetLimits limits_;
  std::map<uint64_t, StoredEntry> byId_;
  std::map<std::string, uint64_t> idByPath_;
  std::map<uint64_t, AssetChangeListener> listeners_;
  uint64_t nextListenerId_ = 1;
};

}  // namespace donner::engine
