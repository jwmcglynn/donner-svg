#include "donner/engine/editor/EngineDockLayout.h"

#include "donner/editor/ImGuiInternalIncludes.h"

namespace donner::engine {

ImGuiID EngineEditorDockSpaceId() {
  return ImHashStr(kEngineEditorDockSpaceName);
}

EngineEditorDockNodes BuildEngineEditorDockLayout(ImGuiID dockspaceId,
                                                  const EngineEditorDockParams& params) {
  EngineEditorDockNodes nodes;
  nodes.root = dockspaceId;

  ImGui::DockBuilderRemoveNode(dockspaceId);
  ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dockspaceId, params.size);

  ImGuiID bottomId = 0;
  ImGuiID upperId = 0;
  ImGui::DockBuilderSplitNode(dockspaceId, ImGuiDir_Down, params.bottomRatio, &bottomId, &upperId);

  ImGuiID leftId = 0;
  ImGuiID middleAndRightId = 0;
  ImGui::DockBuilderSplitNode(upperId, ImGuiDir_Left, params.leftRatio, &leftId, &middleAndRightId);

  ImGuiID rightId = 0;
  ImGuiID centerId = 0;
  ImGui::DockBuilderSplitNode(middleAndRightId, ImGuiDir_Right, params.rightRatio, &rightId,
                              &centerId);

  ImGuiID bottomRightId = 0;
  ImGuiID bottomLeftId = 0;
  ImGui::DockBuilderSplitNode(bottomId, ImGuiDir_Right, params.consoleRatio, &bottomRightId,
                              &bottomLeftId);

  nodes.center = centerId;
  nodes.left = leftId;
  nodes.right = rightId;
  nodes.bottomLeft = bottomLeftId;
  nodes.bottomRight = bottomRightId;

  if (ImGuiDockNode* centerNode = ImGui::DockBuilderGetNode(centerId)) {
    centerNode->SetLocalFlags(centerNode->LocalFlags | ImGuiDockNodeFlags_CentralNode);
  }

  ImGui::DockBuilderDockWindow(kEngineSceneViewWindowName, centerId);
  ImGui::DockBuilderDockWindow(kEngineHierarchyWindowName, leftId);
  ImGui::DockBuilderDockWindow(kEngineInspectorWindowName, rightId);
  ImGui::DockBuilderDockWindow(kEngineTilePaletteWindowName, rightId);
  ImGui::DockBuilderDockWindow(kEngineAssetsWindowName, bottomLeftId);
  ImGui::DockBuilderDockWindow(kEngineConsoleWindowName, bottomRightId);

  ImGui::DockBuilderFinish(dockspaceId);
  return nodes;
}

}  // namespace donner::engine
