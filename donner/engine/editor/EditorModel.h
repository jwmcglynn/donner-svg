#pragma once
/// @file
/// Non-graphical editor model owning the open project, active scene, selection, undo/redo command
/// stack, dirty state, save/load, console log, and registered component metadata.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/engine/editor/EditorCommand.h"
#include "donner/engine/editor/EditorProject.h"
#include "donner/engine/editor/EditorTypes.h"

namespace donner::engine {

/**
 * Central state and mutation hub for the Donner Engine editor.
 *
 * All tools and panels mutate the open scene exclusively through \ref executeCommand or the
 * typed command helper methods below, guaranteeing full undo/redo and exact dirty-state tracking.
 */
class EditorModel {
public:
  /// Maximum console entries retained in memory.
  static constexpr size_t kMaxConsoleEntries = 2048u;

  /// Constructs an editor model with a blank untitled scene and built-in component descriptors.
  EditorModel();

  /// Opens a project folder on disk.
  EditorStatus openProject(const std::filesystem::path& projectRoot,
                           const EditorProjectLimits& limits = {});

  /// Returns the currently open project, or nullptr if no project is open.
  EditorProject* project() UTILS_LIFETIME_BOUND {
    return project_.has_value() ? &(*project_) : nullptr;
  }

  /// Const access to the open project.
  const EditorProject* project() const UTILS_LIFETIME_BOUND {
    return project_.has_value() ? &(*project_) : nullptr;
  }

  /// Replaces the active scene with an empty scene and resets undo history and dirty state.
  void newScene(std::string sceneName = "Untitled");

  /// Opens a scene file relative to the open project root.
  EditorStatus openScene(std::string_view relativePath, const EditorSceneLimits& limits = {});

  /// Saves the active scene to \p relativePath (or its existing path when omitted) inside the
  /// open project and marks the scene clean.
  EditorStatus saveScene(std::string_view relativePath = "", const EditorSceneLimits& limits = {});

  /// Serializes the active scene to canonical JSON without writing to disk.
  EditorResult<std::string> serializeScene(const EditorSceneLimits& limits = {}) const;

  /// Loads a scene directly from canonical JSON bytes (useful without an open project folder).
  EditorStatus loadSceneFromJson(std::string_view jsonSource, std::string scenePath = "",
                                 const EditorSceneLimits& limits = {});

  /// Project-relative path of the active scene, or empty if unsaved.
  const std::string& scenePath() const UTILS_LIFETIME_BOUND { return scenePath_; }

  /// Read-only access to the active scene.
  const EditorScene& scene() const UTILS_LIFETIME_BOUND { return scene_; }

  /// True when the active scene differs from its last saved revision.
  bool isDirty() const { return commands_.currentRevision() != savedRevision_; }

  /// Marks the current command revision as saved/clean.
  void markClean() { savedRevision_ = commands_.currentRevision(); }

  /// Active tile set loaded for the current scene (may be empty if none loaded).
  const TileSetAsset& tileSet() const UTILS_LIFETIME_BOUND { return tileSet_; }

  /// Sets the active tile set used by tile painting and collision preview.
  void setTileSet(TileSetAsset tileSet);

  /// Loads a `.tileset.json` asset from the open project and binds it to the active scene.
  EditorStatus loadTileSet(std::string_view relativePath);

  /// Current entity selection in selection order.
  const std::vector<StableId>& selection() const UTILS_LIFETIME_BOUND { return selection_; }

  /// First selected entity, if any.
  std::optional<StableId> primarySelection() const;

  /// True when \p id is currently selected.
  bool isSelected(StableId id) const;

  /// Replaces selection with a single entity (clears if entity does not exist).
  void selectOnly(StableId id);

  /// Toggles \p id in or out of the current selection.
  void toggleSelection(StableId id);

  /// Replaces selection with \p ids, filtering out unknown IDs.
  void setSelection(const std::vector<StableId>& ids);

  /// Clears all selected entities.
  void clearSelection() { selection_.clear(); }

  /// Executes an undoable command against this model.
  EditorStatus executeCommand(std::unique_ptr<IEditorCommand> command);

  /// Undoes the last command.
  EditorStatus undo();

  /// Redoes the last undone command.
  EditorStatus redo();

  /// Read-only access to the command stack.
  const EditorCommandStack& commands() const UTILS_LIFETIME_BOUND { return commands_; }

  /// Convenience command: creates a new entity and returns its assigned \ref StableId.
  EditorResult<StableId> createEntity(std::string name,
                                      std::optional<StableId> parent = std::nullopt,
                                      std::optional<Transform3D> transform3d = Transform3D{},
                                      std::optional<Transform2D> transform2d = std::nullopt);

  /// Convenience command: deletes an entity and its descendants.
  EditorStatus deleteEntity(StableId id);

  /// Convenience command: duplicates an entity subtree and returns the duplicate root ID.
  EditorResult<StableId> duplicateEntity(StableId id);

  /// Convenience command: renames an entity.
  EditorStatus renameEntity(StableId id, std::string newName);

  /// Convenience command: moves an entity to a new parent and optional sibling index.
  EditorStatus reparentEntity(StableId childId, std::optional<StableId> newParentId,
                              std::optional<size_t> siblingIndex = std::nullopt);

  /// Convenience command: sets an entity's 3D transform.
  EditorStatus setTransform3D(StableId id, const Transform3D& transform);

  /// Convenience command: sets an entity's 2D transform.
  EditorStatus setTransform2D(StableId id, const Transform2D& transform);

  /// Convenience command: sets one component property on an entity.
  EditorStatus setComponentValue(StableId id, std::string componentName, std::string propertyName,
                                 json::JsonValue value);

  /// Convenience command: removes a component from an entity.
  EditorStatus removeComponent(StableId id, std::string componentName);

  /// Convenience command: instantiates an asset into the scene and returns the created entity ID.
  EditorResult<StableId> instantiateAsset(
      std::string assetPath, Vector3d position = Vector3d::Zero(),
      std::optional<StableId> parent = std::nullopt,
      std::optional<EditorAssetType> explicitType = std::nullopt);

  /// Convenience command: paints one or more tiles atomically.
  EditorStatus paintTiles(std::vector<std::pair<TileCoord, TileCell>> tiles);

  /// Convenience command: erases one or more tiles atomically.
  EditorStatus eraseTiles(std::vector<TileCoord> coords);

  /// Convenience command: reverts one or all overrides on a prefab instance.
  EditorStatus revertPrefabOverride(StableId entityId,
                                    std::optional<size_t> overrideIndex = std::nullopt);

  /// Convenience command: applies overrides on a prefab instance back to its prefab asset.
  EditorStatus applyPrefabOverrides(StableId entityId);

  /// Registered component schemas driving the Inspector UI.
  ComponentRegistry& components() UTILS_LIFETIME_BOUND { return componentRegistry_; }

  /// Const access to registered component schemas.
  const ComponentRegistry& components() const UTILS_LIFETIME_BOUND { return componentRegistry_; }

  /// Appends an entry to the editor console.
  void log(ConsoleSeverity severity, std::string category, std::string message);

  /// Convenience helpers for console logging.
  void logInfo(std::string category, std::string message) {
    log(ConsoleSeverity::Info, std::move(category), std::move(message));
  }
  void logWarning(std::string category, std::string message) {
    log(ConsoleSeverity::Warning, std::move(category), std::move(message));
  }
  void logError(std::string category, std::string message) {
    log(ConsoleSeverity::Error, std::move(category), std::move(message));
  }

  /// All retained console entries in chronological order.
  const std::vector<ConsoleEntry>& consoleEntries() const UTILS_LIFETIME_BOUND {
    return consoleEntries_;
  }

  /// Clears all console entries.
  void clearConsole() { consoleEntries_.clear(); }

  /// Mutable scene access reserved strictly for \ref IEditorCommand implementations and
  /// play-mode snapshot restoration. Tools and panels must use \ref executeCommand instead.
  EditorScene& mutableSceneForCommand() UTILS_LIFETIME_BOUND { return scene_; }

private:
  std::optional<EditorProject> project_;
  EditorScene scene_;
  std::string scenePath_;
  TileSetAsset tileSet_;
  std::vector<StableId> selection_;
  EditorCommandStack commands_;
  uint64_t savedRevision_ = 0;
  ComponentRegistry componentRegistry_;
  std::vector<ConsoleEntry> consoleEntries_;
  uint64_t nextLogSequence_ = 1;
};

}  // namespace donner::engine
