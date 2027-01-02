#pragma once
/// @file
/// Top-level integrated Donner Engine editor shell tying together the model, panels, 3D scene
/// viewport, tile painter, embedded Donner SVG editor tabs, play mode, and headless screenshot
/// capture.

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "donner/engine/editor/EditorModel.h"
#include "donner/engine/editor/EditorPanels.h"
#include "donner/engine/editor/EditorPlayController.h"
#include "donner/engine/editor/EmbeddedSvgEditor.h"
#include "donner/engine/editor/EngineDockLayout.h"
#include "donner/engine/editor/ImGuiSoftwareRasterizer.h"
#include "donner/engine/editor/SceneViewport.h"
#include "donner/engine/editor/TilePainter.h"

namespace donner::engine {

/// Integrated Donner Engine editor application (runs both headless and windowed).
class EngineEditorApp {
public:
  EngineEditorApp();
  ~EngineEditorApp();

  EngineEditorApp(const EngineEditorApp&) = delete;
  EngineEditorApp& operator=(const EngineEditorApp&) = delete;

  /// Initializes a headless Dear ImGui context and software rasterizer for size \p width x \p
  /// height.
  void initHeadless(int width = 1440, int height = 900);

  /// Destroys the owned Dear ImGui context if initialized via \ref initHeadless.
  void shutdownHeadless();

  /// Submits one full editor ImGui frame (advancing Play Mode if active).
  void renderFrame(double deltaSeconds = 1.0 / 60.0);

  /// Captures the most recently rendered ImGui frame as a PNG file.
  EditorStatus captureLastFramePng(const std::filesystem::path& outputPath) const;

  /// Runs the scripted demo scenario without a window and saves 4 PNG screenshots into \p
  /// outputDir.
  EditorStatus runHeadlessDemoScript(const std::filesystem::path& projectDir,
                                     const std::filesystem::path& outputDir);

  /// Accessors for subsystems.
  EditorModel& model() { return model_; }
  SceneViewPanel& sceneView() { return sceneView_; }
  TilePainter& tilePainter() { return tilePainter_; }
  EmbeddedSvgEditorManager& svgEditor() { return svgEditor_; }
  EditorPlayController& playController() { return playController_; }
  EditorToolMode activeTool() const { return activeTool_; }
  void setActiveTool(EditorToolMode mode) { activeTool_ = mode; }

private:
  ImTextureID uploadSoftwareTexture(std::string_view key, RgbaImageView image, uint64_t revision);

  EditorModel model_;
  ToolbarPanel toolbar_;
  HierarchyPanel hierarchy_;
  InspectorPanel inspector_;
  AssetsPanel assets_;
  ConsolePanel console_;
  SceneViewPanel sceneView_;
  SoftwareSceneViewport softwareViewport_;
  TilePainter tilePainter_;
  TilePalettePanel tilePalette_;
  EmbeddedSvgEditorManager svgEditor_;
  EditorPlayController playController_;
  ImGuiSoftwareRasterizer rasterizer_;

  EditorToolMode activeTool_ = EditorToolMode::Move;
  ImGuiContext* ownedContext_ = nullptr;
  int displayWidth_ = 1440;
  int displayHeight_ = 900;
  bool dockLayoutBuilt_ = false;
  EngineEditorDockNodes dockNodes_;
  std::string focusWindowName_;

  struct UploadedTex {
    ImTextureID id = 0;
    uint64_t revision = 0;
  };
  std::map<std::string, UploadedTex, std::less<>> textureCache_;
  uint64_t viewportFrameRevision_ = 1;
};

}  // namespace donner::engine
