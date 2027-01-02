#pragma once
/// @file
/// Undoable command interfaces and concrete editing commands for \ref EditorModel.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/engine/editor/EditorTypes.h"

namespace donner::engine {

class EditorModel;

/// Base interface for every mutation applied to an \ref EditorModel.
class IEditorCommand {
public:
  virtual ~IEditorCommand() = default;

  /// Human-readable short description shown in undo/redo menus.
  virtual std::string description() const = 0;

  /// Executes the command for the first time. Fails cleanly without mutating on error.
  virtual EditorStatus execute(EditorModel& model) = 0;

  /// Reverts the effect of \ref execute.
  virtual EditorStatus undo(EditorModel& model) = 0;

  /// Re-applies the effect after \ref undo. Defaults to \ref execute.
  virtual EditorStatus redo(EditorModel& model) { return execute(model); }
};

/**
 * Bounded undo/redo stack tracking exact revision numbers so \ref EditorModel can determine
 * dirty state accurately (including clearing dirty when undone back to the last saved revision).
 */
class EditorCommandStack {
public:
  /// Maximum commands retained in history.
  static constexpr size_t kMaxHistory = 512u;

  /// Executes \p command and pushes it onto the undo stack, discarding any redo branch.
  EditorStatus execute(std::unique_ptr<IEditorCommand> command, EditorModel& model);

  /// Undoes the most recent command.
  EditorStatus undo(EditorModel& model);

  /// Redoes the most recently undone command.
  EditorStatus redo(EditorModel& model);

  /// True when at least one command can be undone.
  bool canUndo() const { return cursor_ > 0; }

  /// True when at least one command can be redone.
  bool canRedo() const { return cursor_ < entries_.size(); }

  /// Description of the next command to undo, or empty string if none.
  std::string undoDescription() const;

  /// Description of the next command to redo, or empty string if none.
  std::string redoDescription() const;

  /// Current command revision ID (0 on fresh stack, unique per executed state).
  uint64_t currentRevision() const;

  /// Number of commands currently in the stack.
  size_t size() const { return entries_.size(); }

  /// Discards all history and resets revision to 0.
  void clear();

private:
  struct Entry {
    std::unique_ptr<IEditorCommand> command;
    uint64_t revisionBefore = 0;
    uint64_t revisionAfter = 0;
  };

  std::vector<Entry> entries_;
  size_t cursor_ = 0;
  uint64_t nextRevision_ = 1;
};

/// Creates a new entity with optional parent and initial 3D transform.
class CreateEntityCommand final : public IEditorCommand {
public:
  CreateEntityCommand(std::string name, std::optional<StableId> parent = std::nullopt,
                      std::optional<Transform3D> transform3d = Transform3D{},
                      std::optional<Transform2D> transform2d = std::nullopt);

  std::string description() const override { return "Create Entity " + name_; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

  /// Stable ID assigned to the created entity (valid after \ref execute).
  StableId createdId() const { return createdId_; }

private:
  std::string name_;
  std::optional<StableId> parent_;
  std::optional<Transform3D> transform3d_;
  std::optional<Transform2D> transform2d_;
  StableId createdId_;
  std::vector<StableId> previousSelection_;
};

/// Deletes an entity and its entire descendant subtree, restoring exact ordering on undo.
class DeleteEntityCommand final : public IEditorCommand {
public:
  explicit DeleteEntityCommand(StableId targetId);

  std::string description() const override { return "Delete Entity"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  struct RemovedEntity {
    size_t originalIndex = 0;
    EditorSceneEntity entity;
  };

  StableId targetId_;
  std::vector<RemovedEntity> removed_;
  std::vector<StableId> previousSelection_;
};

/// Duplicates an entity and its entire descendant subtree with fresh stable IDs.
class DuplicateEntityCommand final : public IEditorCommand {
public:
  explicit DuplicateEntityCommand(StableId sourceId);

  std::string description() const override { return "Duplicate Entity"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

  /// Stable ID of the newly created root duplicate (valid after \ref execute).
  StableId duplicatedRootId() const { return duplicatedRootId_; }

private:
  StableId sourceId_;
  StableId duplicatedRootId_;
  std::vector<EditorSceneEntity> clones_;
  std::vector<StableId> previousSelection_;
};

/// Renames an entity.
class RenameEntityCommand final : public IEditorCommand {
public:
  RenameEntityCommand(StableId targetId, std::string newName);

  std::string description() const override { return "Rename Entity"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId targetId_;
  std::string newName_;
  std::string oldName_;
};

/// Moves an entity under a new parent (or to root) at an optional index among siblings.
class ReparentEntityCommand final : public IEditorCommand {
public:
  ReparentEntityCommand(StableId childId, std::optional<StableId> newParentId,
                        std::optional<size_t> siblingIndex = std::nullopt);

  std::string description() const override { return "Move Entity"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId childId_;
  std::optional<StableId> newParentId_;
  std::optional<size_t> siblingIndex_;
  std::optional<StableId> oldParentId_;
  size_t oldEntityIndex_ = 0;
};

/// Replaces an entity's local 3D transform.
class SetTransform3DCommand final : public IEditorCommand {
public:
  SetTransform3DCommand(StableId targetId, Transform3D newTransform);

  std::string description() const override { return "Set Transform3D"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId targetId_;
  Transform3D newTransform_;
  std::optional<Transform3D> oldTransform_;
};

/// Replaces an entity's local 2D transform.
class SetTransform2DCommand final : public IEditorCommand {
public:
  SetTransform2DCommand(StableId targetId, Transform2D newTransform);

  std::string description() const override { return "Set Transform2D"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId targetId_;
  Transform2D newTransform_;
  std::optional<Transform2D> oldTransform_;
};

/// Sets (or adds) a single property of a component on an entity, tracking prefab overrides if the
/// entity is a prefab instance.
class SetComponentValueCommand final : public IEditorCommand {
public:
  SetComponentValueCommand(StableId targetId, std::string componentName, std::string propertyName,
                           json::JsonValue newValue);

  std::string description() const override { return "Set " + componentName_ + "." + propertyName_; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId targetId_;
  std::string componentName_;
  std::string propertyName_;
  json::JsonValue newValue_;
  bool componentExisted_ = false;
  std::optional<json::JsonValue> oldValue_;
  std::optional<std::vector<EditorPrefabOverride>> oldOverrides_;
};

/// Adds a full component map or removes an existing component from an entity.
class RemoveComponentCommand final : public IEditorCommand {
public:
  RemoveComponentCommand(StableId targetId, std::string componentName);

  std::string description() const override { return "Remove " + componentName_; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId targetId_;
  std::string componentName_;
  EditorPropertyMap oldProperties_;
  bool hadComponent_ = false;
};

/// Instantiates a project asset (SVG, glTF, Prefab, etc.) into the scene at \p position.
class InstantiateAssetCommand final : public IEditorCommand {
public:
  InstantiateAssetCommand(std::string assetPath, Vector3d position = Vector3d::Zero(),
                          std::optional<StableId> parent = std::nullopt,
                          std::optional<EditorAssetType> explicitType = std::nullopt);

  std::string description() const override { return "Instantiate " + assetPath_; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

  /// Stable ID of the instantiated root entity (valid after \ref execute).
  StableId instantiatedId() const { return instantiatedId_; }

private:
  std::string assetPath_;
  Vector3d position_;
  std::optional<StableId> parent_;
  std::optional<EditorAssetType> explicitType_;
  StableId instantiatedId_;
  std::optional<EditorSceneEntity> createdEntity_;
  std::vector<StableId> previousSelection_;
};

/// Paints one or more tile cells in the scene's \ref TileGrid atomically.
class PaintTilesCommand final : public IEditorCommand {
public:
  explicit PaintTilesCommand(std::vector<std::pair<TileCoord, TileCell>> tiles);

  std::string description() const override { return "Paint Tiles"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  std::vector<std::pair<TileCoord, TileCell>> tiles_;
  std::vector<std::pair<TileCoord, std::optional<TileCell>>> previousCells_;
  bool capturedPrevious_ = false;
};

/// Erases one or more tile cells from the scene's \ref TileGrid atomically.
class EraseTilesCommand final : public IEditorCommand {
public:
  explicit EraseTilesCommand(std::vector<TileCoord> coords);

  std::string description() const override { return "Erase Tiles"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  std::vector<TileCoord> coords_;
  std::vector<std::pair<TileCoord, TileCell>> erasedCells_;
  bool capturedPrevious_ = false;
};

/// Reverts one or all overrides on a prefab instance back to the prefab source values.
class RevertPrefabOverrideCommand final : public IEditorCommand {
public:
  explicit RevertPrefabOverrideCommand(StableId entityId,
                                       std::optional<size_t> overrideIndex = std::nullopt);

  std::string description() const override { return "Revert Prefab Override"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId entityId_;
  std::optional<size_t> overrideIndex_;
  EditorSceneEntity beforeEntity_;
  bool capturedBefore_ = false;
};

/// Applies a prefab instance's overrides back to the prefab asset on disk, clearing those
/// overrides on the instance and restoring the prefab file + overrides on undo.
class ApplyPrefabOverrideCommand final : public IEditorCommand {
public:
  explicit ApplyPrefabOverrideCommand(StableId entityId);

  std::string description() const override { return "Apply Prefab Overrides"; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;

private:
  StableId entityId_;
  std::string prefabPath_;
  std::string oldPrefabBytes_;
  std::vector<EditorPrefabOverride> oldOverrides_;
  bool capturedBefore_ = false;
};

/// Groups multiple commands into a single atomic undo/redo step.
class CompositeEditorCommand final : public IEditorCommand {
public:
  CompositeEditorCommand(std::string label, std::vector<std::unique_ptr<IEditorCommand>> children);

  std::string description() const override { return label_; }
  EditorStatus execute(EditorModel& model) override;
  EditorStatus undo(EditorModel& model) override;
  EditorStatus redo(EditorModel& model) override;

private:
  std::string label_;
  std::vector<std::unique_ptr<IEditorCommand>> children_;
};

}  // namespace donner::engine
