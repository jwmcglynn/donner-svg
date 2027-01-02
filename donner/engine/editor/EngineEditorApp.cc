#define IMGUI_DEFINE_MATH_OPERATORS
#include "donner/engine/editor/EngineEditorApp.h"

#include "donner/editor/EditorTheme.h"
#include "donner/editor/ImGuiInternalIncludes.h"
#include "donner/engine/editor/DemoProject.h"
#include "donner/engine/editor/EditorSceneSerializer.h"

namespace donner::engine {

EngineEditorApp::EngineEditorApp() = default;

EngineEditorApp::~EngineEditorApp() {
  shutdownHeadless();
}

void EngineEditorApp::initHeadless(int width, int height) {
  shutdownHeadless();
  displayWidth_ = width;
  displayHeight_ = height;

  IMGUI_CHECKVERSION();
  ownedContext_ = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
  io.DeltaTime = 1.0f / 60.0f;
  io.IniFilename = nullptr;
  io.Fonts->AddFontDefault();
  io.Fonts->Build();

  donner::editor::EditorTheme::Dark(donner::editor::Accent::SignalTeal)
      .applyToImGuiStyle(ImGui::GetStyle());
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowPadding = ImVec2(10.0f, 10.0f);
  style.FramePadding = ImVec2(8.0f, 4.0f);
  style.ItemSpacing = ImVec2(8.0f, 6.0f);
  style.WindowRounding = 0.0f;
  style.TabRounding = 4.0f;
  style.FrameRounding = 4.0f;

  rasterizer_.clearTextures();
  textureCache_.clear();
  (void)rasterizer_.bindFontAtlas(*io.Fonts);
  dockLayoutBuilt_ = false;
}

void EngineEditorApp::shutdownHeadless() {
  if (ownedContext_ != nullptr) {
    ImGui::DestroyContext(ownedContext_);
    ownedContext_ = nullptr;
  }
  rasterizer_.clearTextures();
  textureCache_.clear();
  dockLayoutBuilt_ = false;
}

ImTextureID EngineEditorApp::uploadSoftwareTexture(std::string_view key, RgbaImageView image,
                                                   uint64_t revision) {
  if (!image.valid()) {
    return 0;
  }
  auto it = textureCache_.find(key);
  if (it != textureCache_.end() && it->second.revision == revision) {
    return it->second.id;
  }
  const ImTextureID prevId = it != textureCache_.end() ? it->second.id : 0;
  const ImTextureID nextId = rasterizer_.registerTexture(prevId, image);
  textureCache_[std::string(key)] = UploadedTex{nextId, revision};
  return nextId;
}

void EngineEditorApp::renderFrame(double deltaSeconds) {
  if (playController_.state() == EditorPlayModeState::Playing) {
    (void)playController_.advance(deltaSeconds);
  }

  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(static_cast<float>(displayWidth_), static_cast<float>(displayHeight_));
  io.DeltaTime = static_cast<float>(deltaSeconds > 0.0 ? deltaSeconds : (1.0 / 60.0));

  ImGui::NewFrame();

  ToolbarCallbacks toolbarCb;
  toolbarCb.onSave = [this]() {
    if (!model_.scenePath().empty()) {
      (void)model_.saveScene();
    }
  };
  toolbarCb.onPlay = [this]() {
    if (!playController_.active()) {
      (void)playController_.start(model_, /*seed=*/1);
    } else if (playController_.state() == EditorPlayModeState::Paused) {
      playController_.resume();
    }
  };
  toolbarCb.onPause = [this]() { playController_.togglePause(); };
  toolbarCb.onStep = [this]() { (void)playController_.stepOnce(); };
  toolbarCb.onStop = [this]() { (void)playController_.stop(model_); };
  toolbarCb.onToolChanged = [this](EditorToolMode mode) {
    activeTool_ = mode;
    if (mode == EditorToolMode::TilePaint) {
      focusWindowName_ = kEngineTilePaletteWindowName;
    }
  };

  const float toolbarHeight = toolbar_.render(model_, activeTool_, playController_.state(),
                                              toolbarCb, static_cast<float>(displayWidth_));

  const ImGuiID dockId = EngineEditorDockSpaceId();
  ImGui::SetNextWindowPos(ImVec2(0.0f, toolbarHeight));
  ImGui::SetNextWindowSize(ImVec2(static_cast<float>(displayWidth_),
                                  static_cast<float>(displayHeight_) - toolbarHeight));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::Begin("##EngineEditorDockHost", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
                   ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking);
  if (!dockLayoutBuilt_) {
    EngineEditorDockParams params;
    params.size = ImVec2(static_cast<float>(displayWidth_),
                         static_cast<float>(displayHeight_) - toolbarHeight);
    dockNodes_ = BuildEngineEditorDockLayout(dockId, params);
    dockLayoutBuilt_ = true;
  }
  ImGui::DockSpace(dockId);
  ImGui::End();
  ImGui::PopStyleVar(2);

  const auto svgLookup = [this](std::string_view assetPath) -> RgbaImageView {
    if (model_.project() != nullptr) {
      svgEditor_.previewCache().ensureLoaded(*model_.project(), assetPath, 192);
    }
    return svgEditor_.previewCache().lookup(assetPath);
  };

  const EditorScene* activeScene =
      playController_.active() ? playController_.liveScene() : &model_.scene();
  const std::vector<CollisionSegment2d> collisionSegments =
      ComputePlayPlaneCollisionOutline(activeScene->tileGrid, model_.tileSet());

  SceneViewPanelCallbacks sceneCb;
  sceneCb.uploadViewportTexture = [this](RgbaImageView img) -> ImTextureID {
    return uploadSoftwareTexture("scene_viewport", img, viewportFrameRevision_++);
  };
  sceneCb.onOpenSvgAsset = [this](std::string_view svgPath) {
    auto opened = svgEditor_.openSvgAsset(model_, svgPath);
    if (opened.has_value()) {
      focusWindowName_ = (*opened)->windowTitle();
    }
  };
  sceneCb.onTileClick = [this](const TileCoord& coord, bool erase) {
    (void)tilePainter_.applyBrush(model_, coord.x, coord.z, erase);
  };

  sceneView_.render(model_, softwareViewport_, activeTool_, collisionSegments, svgLookup, sceneCb,
                    playController_.liveScene());

  svgEditor_.renderTabs(
      model_, dockNodes_.center,
      [this](std::string_view key, RgbaImageView img, uint64_t rev) -> ImTextureID {
        return uploadSoftwareTexture(key, img, rev);
      });

  HierarchyCallbacks hierCb;
  hierCb.onOpenSvgAsset = sceneCb.onOpenSvgAsset;
  hierCb.onFocusEntity = [this](StableId id) {
    if (const EditorSceneEntity* ent = model_.scene().find(id)) {
      if (ent->transform3d.has_value()) {
        sceneView_.controller().focusOn(ent->transform3d->position);
      }
    }
  };
  hierarchy_.render(model_, hierCb);

  const InspectorPlayBridge playBridge = playController_.buildInspectorBridge(model_);
  inspector_.render(model_, playBridge);
  tilePalette_.render(model_, tilePainter_, collisionSegments.size());

  AssetsPanelCallbacks assetsCb;
  assetsCb.getThumbnail = [this](std::string_view relPath) -> AssetThumbnailInfo {
    if (model_.project() == nullptr) {
      return {};
    }
    const auto rec = model_.project()->findByPath(relPath);
    if (!rec.has_value() || rec->type != EditorAssetType::Svg) {
      return {};
    }
    svgEditor_.previewCache().ensureLoaded(*model_.project(), relPath, 128);
    const RgbaImageView view = svgEditor_.previewCache().lookup(relPath);
    if (!view.valid()) {
      return {};
    }
    const uint64_t rev = svgEditor_.previewCache().revision(relPath);
    return AssetThumbnailInfo{uploadSoftwareTexture("thumb_" + std::string(relPath), view, rev),
                              view.width, view.height};
  };
  assetsCb.onOpenAsset = [this](const EditorAssetRecord& asset) {
    if (asset.type == EditorAssetType::Svg) {
      auto opened = svgEditor_.openSvgAsset(model_, asset.relativePath);
      if (opened.has_value()) {
        focusWindowName_ = (*opened)->windowTitle();
      }
    } else if (asset.type == EditorAssetType::Scene) {
      (void)model_.openScene(asset.relativePath);
    } else if (asset.type == EditorAssetType::TileSet) {
      (void)model_.loadTileSet(asset.relativePath);
    }
  };
  assetsCb.onInstantiateAsset = [this](const EditorAssetRecord& asset) {
    (void)model_.instantiateAsset(asset.relativePath, Vector3d{0.0, 1.0, 0.0});
  };
  assets_.render(model_, assetsCb);
  console_.render(model_);

  if (!focusWindowName_.empty()) {
    ImGui::SetWindowFocus(focusWindowName_.c_str());
    focusWindowName_.clear();
  }

  RenderPlayModeFrameAccent(playController_.state(), ImVec2(static_cast<float>(displayWidth_),
                                                            static_cast<float>(displayHeight_)));

  ImGui::Render();
}

EditorStatus EngineEditorApp::captureLastFramePng(const std::filesystem::path& outputPath) const {
  const ImDrawData* drawData = ImGui::GetDrawData();
  if (drawData == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No rendered ImGui frame"});
  }
  return rasterizer_.writePng(*drawData, displayWidth_, displayHeight_, outputPath);
}

EditorStatus EngineEditorApp::runHeadlessDemoScript(const std::filesystem::path& projectDir,
                                                    const std::filesystem::path& outputDir) {
  if (EditorStatus status = CreateDemoProject(projectDir); !status.has_value()) {
    return status;
  }
  if (EditorStatus status = model_.openProject(projectDir); !status.has_value()) {
    return status;
  }
  playController_.setGameModule(std::make_shared<DemoWalkerGameModule>(), model_);
  if (EditorStatus status = model_.openScene("scenes/demo_stage.scene.json"); !status.has_value()) {
    return status;
  }
  if (const EditorSceneEntity* explorer = model_.scene().findByName("Explorer")) {
    model_.selectOnly(explorer->id);
  }

  initHeadless(1440, 900);
  sceneView_.controller().camera().target = {0.2, 1.1, 0.0};
  sceneView_.controller().camera().yawRadians = -0.35;
  sceneView_.controller().camera().pitchRadians = 0.28;
  sceneView_.controller().camera().distance = 12.5;

  activeTool_ = EditorToolMode::Move;
  focusWindowName_ = kEngineInspectorWindowName;
  renderFrame();
  renderFrame();
  if (EditorStatus status = captureLastFramePng(outputDir / "01_scene_overview.png");
      !status.has_value()) {
    return status;
  }

  activeTool_ = EditorToolMode::TilePaint;
  tilePainter_.selectedTileId = "slab";
  tilePainter_.heightLevel = 2;
  (void)tilePainter_.applyRectangle(model_, 0, 0, 1, 0);
  focusWindowName_ = kEngineTilePaletteWindowName;
  renderFrame();
  renderFrame();
  if (EditorStatus status = captureLastFramePng(outputDir / "02_tile_painting.png");
      !status.has_value()) {
    return status;
  }

  auto svgTab = svgEditor_.openSvgAsset(model_, "art/explorer.svg");
  if (!svgTab.has_value()) {
    return Unexpected(std::move(svgTab).error());
  }
  if (auto body = (*svgTab)->app().document().document().querySelector("#body"); body.has_value()) {
    (void)(*svgTab)->applyDomAttributeEdit(*body, "fill", "#4c8df6", svgEditor_.previewCache());
  }
  focusWindowName_ = (*svgTab)->windowTitle();
  renderFrame();
  renderFrame();
  if (EditorStatus status = captureLastFramePng(outputDir / "03_svg_editor_tab.png");
      !status.has_value()) {
    return status;
  }

  auto prePlayJson = SaveEditorSceneJson(model_.scene());
  if (!prePlayJson.has_value()) {
    return Unexpected(std::move(prePlayJson).error());
  }
  if (EditorStatus status = playController_.start(model_, /*seed=*/1); !status.has_value()) {
    return status;
  }
  focusWindowName_ = kEngineSceneViewWindowName;
  renderFrame(1.0 / 60.0);
  for (int i = 0; i < 45; ++i) {
    renderFrame(1.0 / 60.0);
  }
  focusWindowName_ = kEngineInspectorWindowName;
  renderFrame(1.0 / 60.0);
  renderFrame(1.0 / 60.0);
  if (EditorStatus status = captureLastFramePng(outputDir / "04_play_mode.png");
      !status.has_value()) {
    return status;
  }

  if (EditorStatus status = playController_.stop(model_); !status.has_value()) {
    return status;
  }
  auto postPlayJson = SaveEditorSceneJson(model_.scene());
  if (!postPlayJson.has_value()) {
    return Unexpected(std::move(postPlayJson).error());
  }
  if (*postPlayJson != *prePlayJson) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState,
                                  "Play/stop did not restore authored scene byte-for-byte"});
  }

  return {};
}

}  // namespace donner::engine
