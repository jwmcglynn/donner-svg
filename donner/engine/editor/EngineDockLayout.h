#pragma once
/// @file
/// Default Unity-style Dear ImGui dock layout for the integrated Donner Engine editor.

#include "donner/editor/ImGuiIncludes.h"

namespace donner::engine {

/// Stable ImGui window titles matching DockBuilder bindings.
inline constexpr const char* kEngineToolbarWindowName = "##EngineToolbar";
inline constexpr const char* kEngineHierarchyWindowName = "Hierarchy";
inline constexpr const char* kEngineSceneViewWindowName = "Scene";
inline constexpr const char* kEngineInspectorWindowName = "Inspector";
inline constexpr const char* kEngineTilePaletteWindowName = "Tile Palette";
inline constexpr const char* kEngineAssetsWindowName = "Assets";
inline constexpr const char* kEngineConsoleWindowName = "Console";

/// Stable name hashed into the integrated editor's root DockSpace ID.
inline constexpr const char* kEngineEditorDockSpaceName = "DonnerEngineEditorDockSpace";

/// Returns the stable root DockSpace ID for the engine editor.
[[nodiscard]] ImGuiID EngineEditorDockSpaceId();

/// Node IDs constructed by \ref BuildEngineEditorDockLayout.
struct EngineEditorDockNodes {
  ImGuiID root = 0;         //!< Root dockspace node.
  ImGuiID center = 0;       //!< Central node hosting Scene View and embedded SVG editor tabs.
  ImGuiID left = 0;         //!< Left column hosting Hierarchy.
  ImGuiID right = 0;        //!< Right column hosting Inspector and Tile Palette tabs.
  ImGuiID bottomLeft = 0;   //!< Bottom-left tray hosting Assets.
  ImGuiID bottomRight = 0;  //!< Bottom-right tray hosting Console.
};

/// Proportions controlling the default engine editor dock layout.
struct EngineEditorDockParams {
  ImVec2 size = ImVec2(1440.0f, 900.0f);  //!< Root dockspace size in logical pixels.
  float leftRatio = 0.19f;                //!< Left column width ratio.
  float rightRatio = 0.25f;               //!< Right column width ratio (of remaining width).
  float bottomRatio = 0.27f;              //!< Bottom tray height ratio.
  float consoleRatio = 0.36f;             //!< Console share of the bottom tray width.
};

/**
 * Builds the default calm multi-pane layout under \p dockspaceId.
 *
 * Requires an active ImGui context with `ImGuiConfigFlags_DockingEnable` inside a frame.
 *
 * @param dockspaceId Root DockSpace ID.
 * @param params Layout dimensions and split ratios.
 * @return Created dock node IDs.
 */
EngineEditorDockNodes BuildEngineEditorDockLayout(ImGuiID dockspaceId,
                                                  const EngineEditorDockParams& params = {});

}  // namespace donner::engine
