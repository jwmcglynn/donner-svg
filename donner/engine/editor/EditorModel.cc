#include "donner/engine/editor/EditorModel.h"

#include <algorithm>

#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {

EditorModel::EditorModel() {
  scene_.name = "Untitled";
  componentRegistry_.registerBuiltins();
}

EditorStatus EditorModel::openProject(const std::filesystem::path& projectRoot,
                                      const EditorProjectLimits& limits) {
  auto opened = EditorProject::Open(projectRoot, limits);
  if (!opened.has_value()) {
    logError("Project", opened.error().message);
    return Unexpected(std::move(opened).error());
  }
  project_ = std::move(*opened);
  const std::string projectName = project_->root().filename().string();
  logInfo("Project", "Opened '" + (projectName.empty() ? project_->root().string() : projectName) +
                         "' (" + std::to_string(project_->allAssets().size()) + " assets)");
  return {};
}

void EditorModel::newScene(std::string sceneName) {
  scene_ = EditorScene{};
  scene_.name = std::move(sceneName);
  scenePath_.clear();
  selection_.clear();
  commands_.clear();
  savedRevision_ = commands_.currentRevision();
  logInfo("Scene", "Created new scene '" + scene_.name + "'");
}

EditorStatus EditorModel::openScene(std::string_view relativePath,
                                    const EditorSceneLimits& limits) {
  if (!project_.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No open project"});
  }
  auto bytes = project_->readAssetBytes(relativePath);
  if (!bytes.has_value()) {
    logError("Scene", "Failed to read scene: " + bytes.error().message);
    return Unexpected(std::move(bytes).error());
  }
  EditorStatus status = loadSceneFromJson(*bytes, std::string(relativePath), limits);
  if (!status.has_value()) {
    logError("Scene", "Failed to load scene: " + status.error().message);
    return status;
  }
  if (!scene_.tileGrid.tileSetAsset.empty()) {
    (void)loadTileSet(scene_.tileGrid.tileSetAsset);
  }
  logInfo("Scene", "Opened scene '" + scenePath_ + "'");
  return {};
}

EditorStatus EditorModel::saveScene(std::string_view relativePath,
                                    const EditorSceneLimits& limits) {
  if (!project_.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No open project"});
  }
  const std::string targetPath = relativePath.empty() ? scenePath_ : std::string(relativePath);
  if (targetPath.empty()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "Scene path is empty"});
  }
  auto json = SaveEditorSceneJson(scene_, limits);
  if (!json.has_value()) {
    logError("Scene", "Failed to serialize scene: " + json.error().message);
    return Unexpected(std::move(json).error());
  }
  if (EditorStatus status = project_->writeAssetBytes(targetPath, *json); !status.has_value()) {
    logError("Scene", "Failed to write scene: " + status.error().message);
    return status;
  }
  scenePath_ = targetPath;
  savedRevision_ = commands_.currentRevision();
  logInfo("Scene", "Saved scene '" + scenePath_ + "'");
  return {};
}

EditorResult<std::string> EditorModel::serializeScene(const EditorSceneLimits& limits) const {
  return SaveEditorSceneJson(scene_, limits);
}

EditorStatus EditorModel::loadSceneFromJson(std::string_view jsonSource, std::string scenePath,
                                            const EditorSceneLimits& limits) {
  auto loaded = LoadEditorSceneJson(jsonSource, limits);
  if (!loaded.has_value()) {
    return Unexpected(std::move(loaded).error());
  }
  scene_ = std::move(*loaded);
  scenePath_ = std::move(scenePath);
  selection_.clear();
  commands_.clear();
  savedRevision_ = commands_.currentRevision();
  return {};
}

void EditorModel::setTileSet(TileSetAsset tileSet) {
  tileSet_ = std::move(tileSet);
  if (tileSet_.cellSize > 0.0) {
    scene_.tileGrid.cellSize = tileSet_.cellSize;
  }
}

EditorStatus EditorModel::loadTileSet(std::string_view relativePath) {
  if (!project_.has_value()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No open project"});
  }
  auto bytes = project_->readAssetBytes(relativePath);
  if (!bytes.has_value()) {
    return Unexpected(std::move(bytes).error());
  }
  auto loaded = LoadTileSetJson(*bytes);
  if (!loaded.has_value()) {
    return Unexpected(std::move(loaded).error());
  }
  tileSet_ = std::move(*loaded);
  scene_.tileGrid.tileSetAsset = std::string(relativePath);
  scene_.tileGrid.cellSize = tileSet_.cellSize;
  return {};
}

std::optional<StableId> EditorModel::primarySelection() const {
  if (selection_.empty()) {
    return std::nullopt;
  }
  return selection_.front();
}

bool EditorModel::isSelected(StableId id) const {
  return std::find(selection_.begin(), selection_.end(), id) != selection_.end();
}

void EditorModel::selectOnly(StableId id) {
  selection_.clear();
  if (scene_.find(id) != nullptr) {
    selection_.push_back(id);
  }
}

void EditorModel::toggleSelection(StableId id) {
  if (scene_.find(id) == nullptr) {
    return;
  }
  const auto it = std::find(selection_.begin(), selection_.end(), id);
  if (it != selection_.end()) {
    selection_.erase(it);
  } else {
    selection_.push_back(id);
  }
}

void EditorModel::setSelection(const std::vector<StableId>& ids) {
  selection_.clear();
  for (StableId id : ids) {
    if (scene_.find(id) != nullptr && !isSelected(id)) {
      selection_.push_back(id);
    }
  }
}

EditorStatus EditorModel::executeCommand(std::unique_ptr<IEditorCommand> command) {
  return commands_.execute(std::move(command), *this);
}

EditorStatus EditorModel::undo() {
  return commands_.undo(*this);
}

EditorStatus EditorModel::redo() {
  return commands_.redo(*this);
}

EditorResult<StableId> EditorModel::createEntity(std::string name, std::optional<StableId> parent,
                                                 std::optional<Transform3D> transform3d,
                                                 std::optional<Transform2D> transform2d) {
  auto cmd =
      std::make_unique<CreateEntityCommand>(std::move(name), parent, transform3d, transform2d);
  CreateEntityCommand* raw = cmd.get();
  if (EditorStatus status = executeCommand(std::move(cmd)); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }
  return raw->createdId();
}

EditorStatus EditorModel::deleteEntity(StableId id) {
  return executeCommand(std::make_unique<DeleteEntityCommand>(id));
}

EditorResult<StableId> EditorModel::duplicateEntity(StableId id) {
  auto cmd = std::make_unique<DuplicateEntityCommand>(id);
  DuplicateEntityCommand* raw = cmd.get();
  if (EditorStatus status = executeCommand(std::move(cmd)); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }
  return raw->duplicatedRootId();
}

EditorStatus EditorModel::renameEntity(StableId id, std::string newName) {
  return executeCommand(std::make_unique<RenameEntityCommand>(id, std::move(newName)));
}

EditorStatus EditorModel::reparentEntity(StableId childId, std::optional<StableId> newParentId,
                                         std::optional<size_t> siblingIndex) {
  return executeCommand(
      std::make_unique<ReparentEntityCommand>(childId, newParentId, siblingIndex));
}

EditorStatus EditorModel::setTransform3D(StableId id, const Transform3D& transform) {
  return executeCommand(std::make_unique<SetTransform3DCommand>(id, transform));
}

EditorStatus EditorModel::setTransform2D(StableId id, const Transform2D& transform) {
  return executeCommand(std::make_unique<SetTransform2DCommand>(id, transform));
}

EditorStatus EditorModel::setComponentValue(StableId id, std::string componentName,
                                            std::string propertyName, json::JsonValue value) {
  return executeCommand(std::make_unique<SetComponentValueCommand>(
      id, std::move(componentName), std::move(propertyName), std::move(value)));
}

EditorStatus EditorModel::removeComponent(StableId id, std::string componentName) {
  return executeCommand(std::make_unique<RemoveComponentCommand>(id, std::move(componentName)));
}

EditorResult<StableId> EditorModel::instantiateAsset(std::string assetPath, Vector3d position,
                                                     std::optional<StableId> parent,
                                                     std::optional<EditorAssetType> explicitType) {
  auto cmd = std::make_unique<InstantiateAssetCommand>(std::move(assetPath), position, parent,
                                                       explicitType);
  InstantiateAssetCommand* raw = cmd.get();
  if (EditorStatus status = executeCommand(std::move(cmd)); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }
  return raw->instantiatedId();
}

EditorStatus EditorModel::paintTiles(std::vector<std::pair<TileCoord, TileCell>> tiles) {
  return executeCommand(std::make_unique<PaintTilesCommand>(std::move(tiles)));
}

EditorStatus EditorModel::eraseTiles(std::vector<TileCoord> coords) {
  return executeCommand(std::make_unique<EraseTilesCommand>(std::move(coords)));
}

EditorStatus EditorModel::revertPrefabOverride(StableId entityId,
                                               std::optional<size_t> overrideIndex) {
  return executeCommand(std::make_unique<RevertPrefabOverrideCommand>(entityId, overrideIndex));
}

EditorStatus EditorModel::applyPrefabOverrides(StableId entityId) {
  return executeCommand(std::make_unique<ApplyPrefabOverrideCommand>(entityId));
}

void EditorModel::log(ConsoleSeverity severity, std::string category, std::string message) {
  if (consoleEntries_.size() >= kMaxConsoleEntries) {
    consoleEntries_.erase(consoleEntries_.begin());
  }
  consoleEntries_.push_back(ConsoleEntry{
      .sequence = nextLogSequence_++,
      .severity = severity,
      .category = std::move(category),
      .message = std::move(message),
  });
}

}  // namespace donner::engine
