#include "donner/engine/editor/EditorCommand.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <unordered_map>

#include "donner/engine/editor/EditorModel.h"
#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {

namespace {

bool IsDescendantOf(const EditorScene& scene, StableId candidate, StableId ancestor) {
  std::optional<StableId> cur = candidate;
  size_t guard = 0;
  while (cur.has_value() && guard <= scene.entities.size()) {
    if (*cur == ancestor) {
      return true;
    }
    const EditorSceneEntity* ent = scene.find(*cur);
    if (ent == nullptr) {
      return false;
    }
    cur = ent->parent;
    ++guard;
  }
  return false;
}

size_t AncestorDepth(const EditorScene& scene, std::optional<StableId> id) {
  size_t depth = 0;
  while (id.has_value() && depth <= EditorSceneLimits{}.maxDepth + 1u) {
    const EditorSceneEntity* ent = scene.find(*id);
    if (ent == nullptr) {
      break;
    }
    ++depth;
    id = ent->parent;
  }
  return depth;
}

size_t MaxSubtreeHeight(const EditorScene& scene, StableId rootId) {
  size_t maxChild = 0;
  for (const EditorSceneEntity& ent : scene.entities) {
    if (ent.parent == rootId) {
      maxChild = std::max(maxChild, 1u + MaxSubtreeHeight(scene, ent.id));
    }
  }
  return maxChild;
}

void UpsertPrefabOverride(EditorPrefabRef& prefab, const EditorPrefabOverride& nextOverride) {
  for (EditorPrefabOverride& existing : prefab.overrides) {
    if (existing.target == nextOverride.target && existing.component == nextOverride.component &&
        existing.property == nextOverride.property) {
      existing = nextOverride;
      return;
    }
  }
  prefab.overrides.push_back(nextOverride);
}

std::string StemFromPath(std::string_view path) {
  std::filesystem::path p(path);
  std::string stem = p.stem().string();
  if (stem.ends_with(".prefab") || stem.ends_with(".scene")) {
    stem = std::filesystem::path(stem).stem().string();
  }
  return stem.empty() ? "AssetInstance" : stem;
}

}  // namespace

EditorStatus EditorCommandStack::execute(std::unique_ptr<IEditorCommand> command,
                                         EditorModel& model) {
  if (command == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Null command"});
  }
  if (EditorStatus status = command->execute(model); !status.has_value()) {
    return status;
  }
  if (cursor_ < entries_.size()) {
    entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(cursor_), entries_.end());
  }
  const uint64_t revBefore = currentRevision();
  const uint64_t revAfter = nextRevision_++;
  entries_.push_back(Entry{std::move(command), revBefore, revAfter});
  cursor_ = entries_.size();

  if (entries_.size() > kMaxHistory) {
    const size_t drop = entries_.size() - kMaxHistory;
    entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(drop));
    cursor_ -= drop;
  }
  return {};
}

EditorStatus EditorCommandStack::undo(EditorModel& model) {
  if (!canUndo()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Nothing to undo"});
  }
  Entry& entry = entries_[cursor_ - 1u];
  if (EditorStatus status = entry.command->undo(model); !status.has_value()) {
    return status;
  }
  --cursor_;
  return {};
}

EditorStatus EditorCommandStack::redo(EditorModel& model) {
  if (!canRedo()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Nothing to redo"});
  }
  Entry& entry = entries_[cursor_];
  if (EditorStatus status = entry.command->redo(model); !status.has_value()) {
    return status;
  }
  ++cursor_;
  return {};
}

std::string EditorCommandStack::undoDescription() const {
  return canUndo() ? entries_[cursor_ - 1u].command->description() : std::string();
}

std::string EditorCommandStack::redoDescription() const {
  return canRedo() ? entries_[cursor_].command->description() : std::string();
}

uint64_t EditorCommandStack::currentRevision() const {
  if (cursor_ == 0) {
    return entries_.empty() ? 0u : entries_.front().revisionBefore;
  }
  return entries_[cursor_ - 1u].revisionAfter;
}

void EditorCommandStack::clear() {
  entries_.clear();
  cursor_ = 0;
  nextRevision_ = 1;
}

CreateEntityCommand::CreateEntityCommand(std::string name, std::optional<StableId> parent,
                                         std::optional<Transform3D> transform3d,
                                         std::optional<Transform2D> transform2d)
    : name_(std::move(name)),
      parent_(parent),
      transform3d_(transform3d),
      transform2d_(transform2d) {}

EditorStatus CreateEntityCommand::execute(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  if (scene.entities.size() >= EditorSceneLimits{}.maxEntities) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Entity limit reached"});
  }
  if (parent_.has_value()) {
    if (scene.find(*parent_) == nullptr) {
      return Unexpected(EditorError{EditorErrorCode::NotFound, "Parent entity not found"});
    }
    if (AncestorDepth(scene, parent_) >= EditorSceneLimits{}.maxDepth) {
      return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Max nesting depth reached"});
    }
  }
  if (!createdId_.isValid()) {
    createdId_ = scene.nextStableId();
  }
  previousSelection_ = model.selection();

  EditorSceneEntity entity;
  entity.id = createdId_;
  entity.name = name_;
  entity.parent = parent_;
  entity.transform3d = transform3d_;
  entity.transform2d = transform2d_;
  scene.entities.push_back(std::move(entity));
  model.selectOnly(createdId_);
  return {};
}

EditorStatus CreateEntityCommand::undo(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  const auto it = std::find_if(scene.entities.begin(), scene.entities.end(),
                               [this](const EditorSceneEntity& e) { return e.id == createdId_; });
  if (it == scene.entities.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Created entity missing on undo"});
  }
  scene.entities.erase(it);
  model.setSelection(previousSelection_);
  return {};
}

DeleteEntityCommand::DeleteEntityCommand(StableId targetId) : targetId_(targetId) {}

EditorStatus DeleteEntityCommand::execute(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  if (scene.find(targetId_) == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity to delete not found"});
  }

  previousSelection_ = model.selection();
  removed_.clear();
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    if (IsDescendantOf(scene, scene.entities[i].id, targetId_)) {
      removed_.push_back(RemovedEntity{i, scene.entities[i]});
    }
  }

  std::set<uint64_t> removedIds;
  for (const RemovedEntity& rem : removed_) {
    removedIds.insert(rem.entity.id.value);
  }
  scene.entities.erase(
      std::remove_if(scene.entities.begin(), scene.entities.end(),
                     [&](const EditorSceneEntity& e) { return removedIds.count(e.id.value) > 0; }),
      scene.entities.end());

  std::vector<StableId> remainingSelection;
  for (StableId sel : previousSelection_) {
    if (removedIds.count(sel.value) == 0) {
      remainingSelection.push_back(sel);
    }
  }
  model.setSelection(remainingSelection);
  return {};
}

EditorStatus DeleteEntityCommand::undo(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  for (const RemovedEntity& rem : removed_) {
    const size_t insertPos = std::min(rem.originalIndex, scene.entities.size());
    scene.entities.insert(scene.entities.begin() + static_cast<std::ptrdiff_t>(insertPos),
                          rem.entity);
  }
  model.setSelection(previousSelection_);
  return {};
}

DuplicateEntityCommand::DuplicateEntityCommand(StableId sourceId) : sourceId_(sourceId) {}

EditorStatus DuplicateEntityCommand::execute(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  if (scene.find(sourceId_) == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity to duplicate not found"});
  }
  previousSelection_ = model.selection();

  if (clones_.empty()) {
    std::vector<EditorSceneEntity> originals;
    for (const EditorSceneEntity& e : scene.entities) {
      if (IsDescendantOf(scene, e.id, sourceId_)) {
        originals.push_back(e);
      }
    }
    if (scene.entities.size() + originals.size() > EditorSceneLimits{}.maxEntities) {
      return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Entity limit exceeded"});
    }
    uint64_t nextId = scene.nextStableId().value;
    std::unordered_map<uint64_t, StableId> idMap;
    for (const EditorSceneEntity& orig : originals) {
      idMap[orig.id.value] = StableId{nextId++};
    }
    duplicatedRootId_ = idMap[sourceId_.value];
    for (EditorSceneEntity copy : originals) {
      const bool isRoot = copy.id == sourceId_;
      copy.id = idMap[copy.id.value];
      if (!isRoot && copy.parent.has_value()) {
        const auto mapped = idMap.find(copy.parent->value);
        if (mapped != idMap.end()) {
          copy.parent = mapped->second;
        }
      }
      if (isRoot && !copy.name.empty()) {
        copy.name += " (Copy)";
      }
      clones_.push_back(std::move(copy));
    }
  }

  for (const EditorSceneEntity& clone : clones_) {
    scene.entities.push_back(clone);
  }
  model.selectOnly(duplicatedRootId_);
  return {};
}

EditorStatus DuplicateEntityCommand::undo(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  std::set<uint64_t> cloneIds;
  for (const EditorSceneEntity& clone : clones_) {
    cloneIds.insert(clone.id.value);
  }
  scene.entities.erase(
      std::remove_if(scene.entities.begin(), scene.entities.end(),
                     [&](const EditorSceneEntity& e) { return cloneIds.count(e.id.value) > 0; }),
      scene.entities.end());
  model.setSelection(previousSelection_);
  return {};
}

RenameEntityCommand::RenameEntityCommand(StableId targetId, std::string newName)
    : targetId_(targetId), newName_(std::move(newName)) {}

EditorStatus RenameEntityCommand::execute(EditorModel& model) {
  if (newName_.size() > EditorSceneLimits{}.maxNameLength) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Entity name too long"});
  }
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity to rename not found"});
  }
  oldName_ = entity->name;
  entity->name = newName_;
  return {};
}

EditorStatus RenameEntityCommand::undo(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on rename undo"});
  }
  entity->name = oldName_;
  return {};
}

ReparentEntityCommand::ReparentEntityCommand(StableId childId, std::optional<StableId> newParentId,
                                             std::optional<size_t> siblingIndex)
    : childId_(childId), newParentId_(newParentId), siblingIndex_(siblingIndex) {}

EditorStatus ReparentEntityCommand::execute(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  auto childIt = std::find_if(scene.entities.begin(), scene.entities.end(),
                              [this](const EditorSceneEntity& e) { return e.id == childId_; });
  if (childIt == scene.entities.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Child entity not found"});
  }
  if (newParentId_.has_value()) {
    if (scene.find(*newParentId_) == nullptr) {
      return Unexpected(EditorError{EditorErrorCode::NotFound, "New parent entity not found"});
    }
    if (IsDescendantOf(scene, *newParentId_, childId_)) {
      return Unexpected(EditorError{EditorErrorCode::CycleDetected,
                                    "Cannot reparent entity into its descendant"});
    }
    const size_t resultingDepth =
        AncestorDepth(scene, newParentId_) + 1u + MaxSubtreeHeight(scene, childId_);
    if (resultingDepth > EditorSceneLimits{}.maxDepth) {
      return Unexpected(
          EditorError{EditorErrorCode::LimitExceeded, "Reparent exceeds max hierarchy depth"});
    }
  }

  oldParentId_ = childIt->parent;
  oldEntityIndex_ = static_cast<size_t>(std::distance(scene.entities.begin(), childIt));

  EditorSceneEntity moved = std::move(*childIt);
  scene.entities.erase(childIt);
  moved.parent = newParentId_;

  if (siblingIndex_.has_value()) {
    size_t seenSiblings = 0;
    size_t insertPos = scene.entities.size();
    for (size_t i = 0; i < scene.entities.size(); ++i) {
      if (scene.entities[i].parent == newParentId_) {
        if (seenSiblings == *siblingIndex_) {
          insertPos = i;
          break;
        }
        ++seenSiblings;
      }
    }
    scene.entities.insert(scene.entities.begin() + static_cast<std::ptrdiff_t>(insertPos),
                          std::move(moved));
  } else {
    scene.entities.push_back(std::move(moved));
  }
  return {};
}

EditorStatus ReparentEntityCommand::undo(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  auto childIt = std::find_if(scene.entities.begin(), scene.entities.end(),
                              [this](const EditorSceneEntity& e) { return e.id == childId_; });
  if (childIt == scene.entities.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on reparent undo"});
  }
  EditorSceneEntity moved = std::move(*childIt);
  scene.entities.erase(childIt);
  moved.parent = oldParentId_;
  const size_t restorePos = std::min(oldEntityIndex_, scene.entities.size());
  scene.entities.insert(scene.entities.begin() + static_cast<std::ptrdiff_t>(restorePos),
                        std::move(moved));
  return {};
}

SetTransform3DCommand::SetTransform3DCommand(StableId targetId, Transform3D newTransform)
    : targetId_(targetId), newTransform_(newTransform) {}

EditorStatus SetTransform3DCommand::execute(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity not found"});
  }
  oldTransform_ = entity->transform3d;
  entity->transform3d = newTransform_;
  return {};
}

EditorStatus SetTransform3DCommand::undo(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on undo"});
  }
  entity->transform3d = oldTransform_;
  return {};
}

SetTransform2DCommand::SetTransform2DCommand(StableId targetId, Transform2D newTransform)
    : targetId_(targetId), newTransform_(newTransform) {}

EditorStatus SetTransform2DCommand::execute(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity not found"});
  }
  oldTransform_ = entity->transform2d;
  entity->transform2d = newTransform_;
  return {};
}

EditorStatus SetTransform2DCommand::undo(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on undo"});
  }
  entity->transform2d = oldTransform_;
  return {};
}

SetComponentValueCommand::SetComponentValueCommand(StableId targetId, std::string componentName,
                                                   std::string propertyName,
                                                   json::JsonValue newValue)
    : targetId_(targetId),
      componentName_(std::move(componentName)),
      propertyName_(std::move(propertyName)),
      newValue_(std::move(newValue)) {}

EditorStatus SetComponentValueCommand::execute(EditorModel& model) {
  if (componentName_.empty() || propertyName_.empty()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidArgument, "Component and property names are required"});
  }
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity not found"});
  }
  auto compIt = entity->components.find(componentName_);
  componentExisted_ = compIt != entity->components.end();
  if (!componentExisted_ &&
      entity->components.size() >= EditorSceneLimits{}.maxComponentsPerEntity) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Component limit exceeded"});
  }
  EditorPropertyMap& props = entity->components[componentName_];
  const auto propIt = props.find(propertyName_);
  if (propIt != props.end()) {
    oldValue_ = propIt->second;
  } else {
    if (props.size() >= EditorSceneLimits{}.maxPropertiesPerComponent) {
      return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Property limit exceeded"});
    }
    oldValue_.reset();
  }
  props[propertyName_] = newValue_;

  if (entity->prefab.has_value()) {
    oldOverrides_ = entity->prefab->overrides;
    UpsertPrefabOverride(*entity->prefab, EditorPrefabOverride{
                                              .target = "",
                                              .component = componentName_,
                                              .property = propertyName_,
                                              .value = newValue_,
                                              .remove = false,
                                          });
  } else {
    oldOverrides_.reset();
  }
  return {};
}

EditorStatus SetComponentValueCommand::undo(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on undo"});
  }
  if (!componentExisted_) {
    entity->components.erase(componentName_);
  } else {
    auto compIt = entity->components.find(componentName_);
    if (compIt != entity->components.end()) {
      if (oldValue_.has_value()) {
        compIt->second[propertyName_] = *oldValue_;
      } else {
        compIt->second.erase(propertyName_);
      }
    }
  }
  if (entity->prefab.has_value() && oldOverrides_.has_value()) {
    entity->prefab->overrides = *oldOverrides_;
  }
  return {};
}

RemoveComponentCommand::RemoveComponentCommand(StableId targetId, std::string componentName)
    : targetId_(targetId), componentName_(std::move(componentName)) {}

EditorStatus RemoveComponentCommand::execute(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity not found"});
  }
  auto it = entity->components.find(componentName_);
  if (it == entity->components.end()) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Component not found on entity"});
  }
  hadComponent_ = true;
  oldProperties_ = it->second;
  entity->components.erase(it);
  return {};
}

EditorStatus RemoveComponentCommand::undo(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(targetId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on undo"});
  }
  if (hadComponent_) {
    entity->components[componentName_] = oldProperties_;
  }
  return {};
}

InstantiateAssetCommand::InstantiateAssetCommand(std::string assetPath, Vector3d position,
                                                 std::optional<StableId> parent,
                                                 std::optional<EditorAssetType> explicitType)
    : assetPath_(std::move(assetPath)),
      position_(position),
      parent_(parent),
      explicitType_(explicitType) {}

EditorStatus InstantiateAssetCommand::execute(EditorModel& model) {
  if (assetPath_.empty()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidArgument, "Asset path must not be empty"});
  }
  EditorScene& scene = model.mutableSceneForCommand();
  if (scene.entities.size() >= EditorSceneLimits{}.maxEntities) {
    return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Entity limit exceeded"});
  }
  if (parent_.has_value() && scene.find(*parent_) == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Parent entity not found"});
  }

  previousSelection_ = model.selection();

  if (!createdEntity_.has_value()) {
    EditorAssetType type = EditorAssetType::Svg;
    if (explicitType_.has_value()) {
      type = *explicitType_;
    } else if (model.project() != nullptr) {
      if (const auto rec = model.project()->findByPath(assetPath_)) {
        type = rec->type;
      } else if (const auto inferred = InferEditorAssetType(assetPath_)) {
        type = *inferred;
      }
    } else if (const auto inferred = InferEditorAssetType(assetPath_)) {
      type = *inferred;
    }

    EditorSceneEntity entity;
    entity.id = scene.nextStableId();
    entity.name = StemFromPath(assetPath_);
    entity.parent = parent_;
    entity.transform3d = Transform3D{.position = position_};

    if (type == EditorAssetType::Prefab) {
      entity.prefab = EditorPrefabRef{.source = assetPath_, .overrides = {}};
      if (model.project() != nullptr) {
        if (auto bytes = model.project()->readAssetBytes(assetPath_); bytes.has_value()) {
          if (auto prefabScene = LoadEditorSceneJson(*bytes);
              prefabScene.has_value() && !prefabScene->entities.empty()) {
            const EditorSceneEntity& proto = prefabScene->entities.front();
            if (!proto.name.empty()) {
              entity.name = proto.name;
            }
            entity.components = proto.components;
            if (proto.transform3d.has_value()) {
              entity.transform3d = *proto.transform3d;
              entity.transform3d->position = position_;
            }
          }
        }
      }
    } else if (type == EditorAssetType::Svg) {
      entity.components["SvgSprite"] = {
          {"asset", json::JsonValue(assetPath_)},
          {"width", json::JsonValue(1.5)},
          {"height", json::JsonValue(2.0)},
          {"faceCamera", json::JsonValue(true)},
      };
    } else if (type == EditorAssetType::Gltf) {
      entity.components["MeshRenderer"] = {
          {"meshAsset", json::JsonValue(assetPath_)},
          {"color",
           json::JsonValue(json::JsonValue::Array{json::JsonValue(0.85), json::JsonValue(0.88),
                                                  json::JsonValue(0.92), json::JsonValue(1.0)})},
          {"castShadow", json::JsonValue(true)},
      };
    }

    entity.components["AssetInstance"] = {
        {"assetPath", json::JsonValue(assetPath_)},
        {"assetType", json::JsonValue(std::string(EditorAssetTypeName(type)))},
    };
    instantiatedId_ = entity.id;
    createdEntity_ = std::move(entity);
  }

  scene.entities.push_back(*createdEntity_);
  model.selectOnly(instantiatedId_);
  return {};
}

EditorStatus InstantiateAssetCommand::undo(EditorModel& model) {
  EditorScene& scene = model.mutableSceneForCommand();
  const auto it =
      std::find_if(scene.entities.begin(), scene.entities.end(),
                   [this](const EditorSceneEntity& e) { return e.id == instantiatedId_; });
  if (it == scene.entities.end()) {
    return Unexpected(
        EditorError{EditorErrorCode::NotFound, "Instantiated entity missing on undo"});
  }
  scene.entities.erase(it);
  model.setSelection(previousSelection_);
  return {};
}

PaintTilesCommand::PaintTilesCommand(std::vector<std::pair<TileCoord, TileCell>> tiles)
    : tiles_(std::move(tiles)) {}

EditorStatus PaintTilesCommand::execute(EditorModel& model) {
  TileGrid& grid = model.mutableSceneForCommand().tileGrid;
  for (const auto& [coord, cell] : tiles_) {
    (void)coord;
    if (cell.tileId.empty() || cell.rotationSteps >= 4u) {
      return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Invalid tile cell"});
    }
  }
  if (!capturedPrevious_) {
    previousCells_.clear();
    previousCells_.reserve(tiles_.size());
    size_t addedCount = 0;
    std::set<TileCoord> seen;
    for (const auto& [coord, cell] : tiles_) {
      (void)cell;
      if (!seen.insert(coord).second) {
        continue;
      }
      const auto it = grid.cells.find(coord);
      if (it != grid.cells.end()) {
        previousCells_.emplace_back(coord, it->second);
      } else {
        previousCells_.emplace_back(coord, std::nullopt);
        ++addedCount;
      }
    }
    if (grid.cells.size() + addedCount > EditorSceneLimits{}.maxTiles) {
      return Unexpected(EditorError{EditorErrorCode::LimitExceeded, "Tile grid limit exceeded"});
    }
    capturedPrevious_ = true;
  }

  for (const auto& [coord, cell] : tiles_) {
    grid.cells[coord] = cell;
  }
  return {};
}

EditorStatus PaintTilesCommand::undo(EditorModel& model) {
  TileGrid& grid = model.mutableSceneForCommand().tileGrid;
  for (const auto& [coord, prev] : previousCells_) {
    if (prev.has_value()) {
      grid.cells[coord] = *prev;
    } else {
      grid.cells.erase(coord);
    }
  }
  return {};
}

EraseTilesCommand::EraseTilesCommand(std::vector<TileCoord> coords) : coords_(std::move(coords)) {}

EditorStatus EraseTilesCommand::execute(EditorModel& model) {
  TileGrid& grid = model.mutableSceneForCommand().tileGrid;
  if (!capturedPrevious_) {
    erasedCells_.clear();
    std::set<TileCoord> seen;
    for (const TileCoord& coord : coords_) {
      if (!seen.insert(coord).second) {
        continue;
      }
      const auto it = grid.cells.find(coord);
      if (it != grid.cells.end()) {
        erasedCells_.emplace_back(coord, it->second);
      }
    }
    capturedPrevious_ = true;
  }
  for (const auto& [coord, cell] : erasedCells_) {
    (void)cell;
    grid.cells.erase(coord);
  }
  return {};
}

EditorStatus EraseTilesCommand::undo(EditorModel& model) {
  TileGrid& grid = model.mutableSceneForCommand().tileGrid;
  for (const auto& [coord, cell] : erasedCells_) {
    grid.cells[coord] = cell;
  }
  return {};
}

RevertPrefabOverrideCommand::RevertPrefabOverrideCommand(StableId entityId,
                                                         std::optional<size_t> overrideIndex)
    : entityId_(entityId), overrideIndex_(overrideIndex) {}

EditorStatus RevertPrefabOverrideCommand::execute(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(entityId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Prefab instance entity not found"});
  }
  if (!entity->prefab.has_value()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidState, "Entity is not a prefab instance"});
  }
  if (overrideIndex_.has_value() && *overrideIndex_ >= entity->prefab->overrides.size()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidArgument, "Prefab override index out of range"});
  }

  if (!capturedBefore_) {
    beforeEntity_ = *entity;
    capturedBefore_ = true;
  }

  std::optional<EditorSceneEntity> prefabProto;
  if (model.project() != nullptr) {
    if (auto bytes = model.project()->readAssetBytes(entity->prefab->source); bytes.has_value()) {
      if (auto loaded = LoadEditorSceneJson(*bytes);
          loaded.has_value() && !loaded->entities.empty()) {
        prefabProto = loaded->entities.front();
      }
    }
  }

  auto revertSingle = [&](const EditorPrefabOverride& ov) {
    if (prefabProto.has_value()) {
      const auto compIt = prefabProto->components.find(ov.component);
      if (compIt != prefabProto->components.end()) {
        const auto propIt = compIt->second.find(ov.property);
        if (propIt != compIt->second.end()) {
          entity->components[ov.component][ov.property] = propIt->second;
          return;
        }
      }
    }
    auto entCompIt = entity->components.find(ov.component);
    if (entCompIt != entity->components.end()) {
      entCompIt->second.erase(ov.property);
    }
  };

  if (overrideIndex_.has_value()) {
    const EditorPrefabOverride ov = entity->prefab->overrides[*overrideIndex_];
    entity->prefab->overrides.erase(entity->prefab->overrides.begin() +
                                    static_cast<std::ptrdiff_t>(*overrideIndex_));
    revertSingle(ov);
  } else {
    const std::vector<EditorPrefabOverride> allOverrides = entity->prefab->overrides;
    entity->prefab->overrides.clear();
    for (const EditorPrefabOverride& ov : allOverrides) {
      revertSingle(ov);
    }
  }
  return {};
}

EditorStatus RevertPrefabOverrideCommand::undo(EditorModel& model) {
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(entityId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on undo"});
  }
  *entity = beforeEntity_;
  return {};
}

ApplyPrefabOverrideCommand::ApplyPrefabOverrideCommand(StableId entityId) : entityId_(entityId) {}

EditorStatus ApplyPrefabOverrideCommand::execute(EditorModel& model) {
  if (model.project() == nullptr) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidState, "Open project required to apply prefab"});
  }
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(entityId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Prefab instance entity not found"});
  }
  if (!entity->prefab.has_value()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidState, "Entity is not a prefab instance"});
  }

  prefabPath_ = entity->prefab->source;
  auto rawBytes = model.project()->readAssetBytes(prefabPath_);
  if (!rawBytes.has_value()) {
    return Unexpected(std::move(rawBytes).error());
  }
  auto loaded = LoadEditorSceneJson(*rawBytes);
  if (!loaded.has_value()) {
    return Unexpected(std::move(loaded).error());
  }
  if (loaded->entities.empty()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidState, "Prefab scene has no root entity"});
  }

  if (!capturedBefore_) {
    oldPrefabBytes_ = *rawBytes;
    oldOverrides_ = entity->prefab->overrides;
    capturedBefore_ = true;
  }

  EditorSceneEntity& proto = loaded->entities.front();
  for (const EditorPrefabOverride& ov : entity->prefab->overrides) {
    if (ov.remove) {
      if (ov.property.empty()) {
        proto.components.erase(ov.component);
      } else if (auto compIt = proto.components.find(ov.component);
                 compIt != proto.components.end()) {
        compIt->second.erase(ov.property);
      }
    } else {
      proto.components[ov.component][ov.property] = ov.value;
    }
  }

  auto updatedBytes = SaveEditorSceneJson(*loaded);
  if (!updatedBytes.has_value()) {
    return Unexpected(std::move(updatedBytes).error());
  }
  if (EditorStatus writeStatus = model.project()->writeAssetBytes(prefabPath_, *updatedBytes);
      !writeStatus.has_value()) {
    return writeStatus;
  }
  entity->prefab->overrides.clear();
  return {};
}

EditorStatus ApplyPrefabOverrideCommand::undo(EditorModel& model) {
  if (model.project() == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "Open project required on undo"});
  }
  EditorSceneEntity* entity = model.mutableSceneForCommand().find(entityId_);
  if (entity == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::NotFound, "Entity missing on undo"});
  }
  if (EditorStatus writeStatus = model.project()->writeAssetBytes(prefabPath_, oldPrefabBytes_);
      !writeStatus.has_value()) {
    return writeStatus;
  }
  if (entity->prefab.has_value()) {
    entity->prefab->overrides = oldOverrides_;
  }
  return {};
}

CompositeEditorCommand::CompositeEditorCommand(
    std::string label, std::vector<std::unique_ptr<IEditorCommand>> children)
    : label_(std::move(label)), children_(std::move(children)) {}

EditorStatus CompositeEditorCommand::execute(EditorModel& model) {
  for (size_t i = 0; i < children_.size(); ++i) {
    if (EditorStatus status = children_[i]->execute(model); !status.has_value()) {
      for (size_t j = i; j > 0; --j) {
        (void)children_[j - 1u]->undo(model);
      }
      return status;
    }
  }
  return {};
}

EditorStatus CompositeEditorCommand::undo(EditorModel& model) {
  for (size_t i = children_.size(); i > 0; --i) {
    if (EditorStatus status = children_[i - 1u]->undo(model); !status.has_value()) {
      return status;
    }
  }
  return {};
}

EditorStatus CompositeEditorCommand::redo(EditorModel& model) {
  for (size_t i = 0; i < children_.size(); ++i) {
    if (EditorStatus status = children_[i]->redo(model); !status.has_value()) {
      for (size_t j = i; j > 0; --j) {
        (void)children_[j - 1u]->undo(model);
      }
      return status;
    }
  }
  return {};
}

}  // namespace donner::engine
