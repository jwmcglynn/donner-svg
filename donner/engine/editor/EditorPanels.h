#pragma once
/// @file
/// Dear ImGui editor panels: Toolbar, Hierarchy, Inspector (table-driven from ComponentRegistry),
/// Assets browser, and Console.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/editor/ImGuiIncludes.h"
#include "donner/engine/editor/EditorModel.h"

namespace donner::engine {

/// ImGui drag-and-drop payload identifier for dragging an asset path from \ref AssetsPanel.
inline constexpr const char* kAssetDragPayloadType = "DONNER_ENGINE_ASSET";

/// ImGui drag-and-drop payload identifier for dragging a \ref StableId inside \ref HierarchyPanel.
inline constexpr const char* kEntityDragPayloadType = "DONNER_ENGINE_ENTITY";

/// Active editing tool shown in the toolbar and handled by the scene viewport.
enum class EditorToolMode : uint8_t {
  Select,
  Move,
  Rotate,
  Scale,
  TilePaint,
};

/// Play mode visual/control state surfaced to panels.
enum class EditorPlayModeState : uint8_t {
  Editing,
  Playing,
  Paused,
};

/// Thumbnail descriptor optionally provided for an asset card in \ref AssetsPanel.
struct AssetThumbnailInfo {
  ImTextureID textureId = 0;  //!< Registered ImGui texture handle, or 0 for vector badge fallback.
  int width = 0;              //!< Pixel width.
  int height = 0;             //!< Pixel height.
};

/// Callbacks wired from \ref ToolbarPanel into the editor shell.
struct ToolbarCallbacks {
  std::function<void()> onSave;
  std::function<void()> onPlay;
  std::function<void()> onPause;
  std::function<void()> onStep;
  std::function<void()> onStop;
  std::function<void(EditorToolMode)> onToolChanged;
};

/// Top toolbar hosting save, undo/redo, active tool toggles, and Play/Pause/Step/Stop controls.
class ToolbarPanel {
public:
  /// Renders the top toolbar strip inside the current ImGui frame and returns its height in pixels.
  float render(EditorModel& model, EditorToolMode activeTool, EditorPlayModeState playState,
               const ToolbarCallbacks& callbacks, float width);

  /// Programmatic trigger used by headless tests.
  void triggerPlay(const ToolbarCallbacks& callbacks) const {
    if (callbacks.onPlay) {
      callbacks.onPlay();
    }
  }
  void triggerPause(const ToolbarCallbacks& callbacks) const {
    if (callbacks.onPause) {
      callbacks.onPause();
    }
  }
  void triggerStep(const ToolbarCallbacks& callbacks) const {
    if (callbacks.onStep) {
      callbacks.onStep();
    }
  }
  void triggerStop(const ToolbarCallbacks& callbacks) const {
    if (callbacks.onStop) {
      callbacks.onStop();
    }
  }
};

/// Callbacks from \ref HierarchyPanel to the integrated editor shell.
struct HierarchyCallbacks {
  std::function<void(std::string_view svgAssetPath)> onOpenSvgAsset;
  std::function<void(StableId entityId)> onFocusEntity;
};

/// Scene hierarchy panel showing parent/child entity tree with selection, CRUD, and drag reparent.
class HierarchyPanel {
public:
  /// Renders the Hierarchy dock window.
  void render(EditorModel& model, const HierarchyCallbacks& callbacks = {});

  /// Non-ImGui seam that routes a hierarchy drag-drop reparent through \ref EditorModel commands.
  EditorStatus handleDropReparent(EditorModel& model, StableId childId,
                                  std::optional<StableId> newParentId);

  /// Current search filter text.
  const std::string& searchFilter() const { return searchFilter_; }

  /// Sets the search filter programmatically.
  void setSearchFilter(std::string filter) { searchFilter_ = std::move(filter); }

private:
  void renderEntityNode(EditorModel& model, const EditorSceneEntity& entity,
                        const HierarchyCallbacks& callbacks);

  std::string searchFilter_;
  std::optional<StableId> renamingEntity_;
  std::string renameBuffer_;
};

/// Optional play-mode inspection bridge allowing Inspector to view a live play entity and
/// promote chosen values back to the authored scene.
struct InspectorPlayBridge {
  bool active = false;                              //!< True while play mode is active.
  const EditorSceneEntity* liveEntity = nullptr;    //!< Live play snapshot of selected entity.
  std::function<void(StableId)> onKeepTransform3D;  //!< Copies live Transform3D back.
  std::function<void(StableId, std::string_view, std::string_view)>
      onKeepComponentProperty;  //!< Copies one live component property back.
};

/// Component-table-driven Inspector panel rendering entity transforms, prefab overrides, and
/// fields for every registered component without per-game UI code.
class InspectorPanel {
public:
  /// Renders the Inspector dock window.
  void render(EditorModel& model, const InspectorPlayBridge& playBridge = {});

  /// Programmatic helper validating and applying a component field edit through commands, obeying
  /// the field's registered range clamping.
  static EditorStatus ApplyFieldEdit(EditorModel& model, StableId entityId,
                                     std::string_view componentName,
                                     const ComponentFieldDesc& field, json::JsonValue newValue);

  /// Formats a field label with optional unit suffix (`"Speed (m/s)"`).
  static std::string FormatFieldLabel(const ComponentFieldDesc& field);

private:
  void renderPrefabHeader(EditorModel& model, const EditorSceneEntity& entity);
  void renderTransform3DSection(EditorModel& model, const EditorSceneEntity& entity,
                                const InspectorPlayBridge& playBridge);
  void renderComponentSection(EditorModel& model, const EditorSceneEntity& entity,
                              const std::string& compName, const EditorPropertyMap& props,
                              const ComponentDesc* desc, const InspectorPlayBridge& playBridge);
  void renderFieldWidget(EditorModel& model, StableId entityId, const std::string& compName,
                         const ComponentFieldDesc& field, const json::JsonValue& currentVal,
                         const InspectorPlayBridge& playBridge);
};

/// Callbacks wired from \ref AssetsPanel to the editor shell.
struct AssetsPanelCallbacks {
  std::function<AssetThumbnailInfo(std::string_view relativePath)> getThumbnail;
  std::function<void(const EditorAssetRecord&)> onOpenAsset;
  std::function<void(const EditorAssetRecord&)> onInstantiateAsset;
};

/// Project asset browser with folders, thumbnails, search, drag-to-scene, and import by drop or
/// button.
class AssetsPanel {
public:
  /// Renders the Assets dock window.
  void render(EditorModel& model, const AssetsPanelCallbacks& callbacks = {});

  /// Handles OS/external files dropped onto the Assets panel, importing each into the selected
  /// folder.
  std::vector<EditorResult<EditorAssetRecord>> handleExternalFileDrop(
      EditorModel& model, const std::vector<std::filesystem::path>& externalFiles);

  /// Currently selected folder prefix (`""` for project root).
  const std::string& selectedFolder() const { return selectedFolder_; }

  /// Sets the active folder filter.
  void setSelectedFolder(std::string folder) { selectedFolder_ = std::move(folder); }

  /// Current search query string.
  const std::string& searchQuery() const { return searchQuery_; }

  /// Sets the search query string.
  void setSearchQuery(std::string query) { searchQuery_ = std::move(query); }

  /// Active optional asset type filter.
  std::optional<EditorAssetType> typeFilter() const { return typeFilter_; }

  /// Sets the asset type filter.
  void setTypeFilter(std::optional<EditorAssetType> filter) { typeFilter_ = filter; }

private:
  std::string selectedFolder_;
  std::string searchQuery_;
  std::optional<EditorAssetType> typeFilter_;
  std::string importPathBuffer_;
  bool showImportPopup_ = false;
  std::string selectedAssetPath_;
};

/// Console panel displaying editor and game log messages with severity filters and search.
class ConsolePanel {
public:
  /// Renders the Console dock window.
  void render(EditorModel& model);

  /// Severity visibility toggles.
  bool showInfo = true;
  bool showWarnings = true;
  bool showErrors = true;
  std::string searchFilter;
};

/// Draws a clear colored border around the viewport frame while play mode is active or paused.
void RenderPlayModeFrameAccent(EditorPlayModeState playState, ImVec2 displaySize);

}  // namespace donner::engine
