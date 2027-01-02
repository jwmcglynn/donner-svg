#pragma once
/// @file
/// Embedded Donner SVG editor tabs inside the integrated engine editor, using Donner's existing
/// `EditorApp`, `LayersPanel`, `TextEditor`, `DocumentSyncController`, `SelectTool`, and
/// `svg::Renderer` classes with live scene preview propagation and asset saving.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/ImGuiIncludes.h"
#include "donner/editor/LayersPanel.h"
#include "donner/editor/SelectTool.h"
#include "donner/editor/TextEditor.h"
#include "donner/engine/editor/EditorModel.h"
#include "donner/engine/editor/SceneViewport.h"
#include "donner/svg/renderer/Renderer.h"

namespace donner::engine {

/// Tightly-packed RGBA8 bitmap rasterized by Donner from an SVG document or asset file.
struct SvgPreviewBitmap {
  int width = 0;                    //!< Width in pixels.
  int height = 0;                   //!< Height in pixels.
  std::vector<uint8_t> rgbaPixels;  //!< Tightly packed RGBA8 pixel data (width * height * 4).
  uint64_t revision = 0;            //!< Monotonic revision bumped whenever pixels update.

  /// Non-owning view into \ref rgbaPixels.
  RgbaImageView view() const {
    return RgbaImageView{width, height, rgbaPixels.empty() ? nullptr : rgbaPixels.data()};
  }
};

/**
 * Caches Donner-rendered RGBA8 previews for SVG assets used in the 3D scene viewport and Assets
 * panel thumbnails, updating immediately whenever an embedded SVG editor tab mutates a document.
 */
class SvgPreviewCache {
public:
  /// Rasterizes raw SVG bytes with Donner and stores the resulting RGBA8 bitmap under \p assetPath.
  EditorStatus updateFromSvgBytes(std::string_view assetPath, std::string_view svgBytes,
                                  int targetSizePx = 192);

  /// Rasterizes a live \ref donner::svg::SVGDocument directly and updates the cache entry.
  EditorStatus updateFromDocument(std::string_view assetPath, svg::SVGDocument& document,
                                  int targetSizePx = 192);

  /// Ensures an asset from \p project is rasterized if not already cached.
  void ensureLoaded(const EditorProject& project, std::string_view assetPath,
                    int targetSizePx = 192);

  /// Returns a view of the cached RGBA8 bitmap for \p assetPath, or an invalid view if absent.
  RgbaImageView lookup(std::string_view assetPath) const;

  /// Returns the monotonic revision of \p assetPath, or 0 if not cached.
  uint64_t revision(std::string_view assetPath) const;

  /// Drops all cached bitmaps.
  void clear() { entries_.clear(); }

private:
  svg::Renderer renderer_;
  std::map<std::string, SvgPreviewBitmap, std::less<>> entries_;
  uint64_t nextRevision_ = 1;
};

/// Callback uploading an RGBA8 preview bitmap to an ImGui texture ID.
using SvgPreviewTextureUploader =
    std::function<ImTextureID(std::string_view key, RgbaImageView bitmap, uint64_t revision)>;

/**
 * One embedded Donner SVG editor tab backed by Donner's `EditorApp`, `LayersPanel`, `TextEditor`,
 * `SelectTool`, and `DocumentSyncController`.
 */
class EmbeddedSvgTab {
public:
  /// Constructs an empty tab for \p assetPath.
  explicit EmbeddedSvgTab(std::string assetPath);

  /// Project-relative path of the SVG asset being edited.
  const std::string& assetPath() const { return assetPath_; }

  /// Unique ImGui window title for docking inside the central workspace alongside `"Scene"`.
  std::string windowTitle() const;

  /// Loads \p svgBytes into Donner's `EditorApp`, `TextEditor`, and `LayersPanel` and renders
  /// the initial preview.
  EditorStatus load(std::string_view svgBytes, SvgPreviewCache& cache);

  /// Applies a DOM-level attribute edit through `EditorApp::applyMutation` + `flushFrame` and
  /// immediately updates the live scene preview cache.
  EditorStatus applyDomAttributeEdit(svg::SVGElement element, std::string attrName,
                                     std::string value, SvgPreviewCache& cache);

  /// Applies an incremental source-pane text edit through `TextEditor` + `DocumentSyncController`
  /// and immediately updates the live scene preview cache.
  EditorStatus applySourceTextEdit(std::string_view newSvgSource, SvgPreviewCache& cache);

  /// Undoes the last SVG edit inside this tab and updates the live scene preview cache.
  bool undo(SvgPreviewCache& cache);

  /// Redoes the last undone SVG edit inside this tab and updates the live scene preview cache.
  bool redo(SvgPreviewCache& cache);

  /// Writes the current SVG document source back to the open project asset and clears dirty state.
  EditorStatus saveToProject(EditorModel& model, SvgPreviewCache& cache);

  /// Renders the tab contents inside an ImGui window docked into \p centerDockId.
  void render(EditorModel& model, SvgPreviewCache& cache, ImGuiID centerDockId,
              const SvgPreviewTextureUploader& textureUploader = {});

  /// Whether this tab has unsaved edits.
  bool isDirty() const { return app_.isDirty(); }

  /// Whether the user has kept this tab open (false once the tab close button is clicked).
  bool isOpen() const { return open_; }

  /// Current accepted SVG source text from Donner's `AsyncSVGDocument`.
  std::string currentSourceText() const;

  /// Underlying Donner `EditorApp` instance.
  donner::editor::EditorApp& app() { return app_; }
  /// Const access to the underlying Donner `EditorApp`.
  const donner::editor::EditorApp& app() const { return app_; }

  /// Latest rendered RGBA8 preview bitmap for this tab's SVG canvas.
  RgbaImageView previewBitmap() const { return canvasPreview_.view(); }

private:
  void refreshPreviewAndLayers(SvgPreviewCache& cache);

  std::string assetPath_;
  donner::editor::EditorApp app_;
  donner::editor::TextEditor textEditor_;
  donner::editor::LayersPanel layersPanel_;
  donner::editor::SelectTool selectTool_;
  donner::editor::DocumentSyncController syncController_;
  svg::Renderer canvasRenderer_;
  SvgPreviewBitmap canvasPreview_;
  uint64_t lastRenderedVersion_ = 0;
  float zoom_ = 1.0f;
  bool open_ = true;
  bool requestFocus_ = false;
  bool dockedOnce_ = false;
};

/**
 * Manages open embedded Donner SVG editor tabs and the shared \ref SvgPreviewCache so edits
 * inside any SVG tab appear immediately in the 3D scene and save cleanly to the asset.
 */
class EmbeddedSvgEditorManager {
public:
  /// Opens (or focuses if already open) an embedded Donner SVG editor tab for \p assetPath.
  EditorResult<EmbeddedSvgTab*> openSvgAsset(EditorModel& model, std::string_view assetPath);

  /// Finds an already-open tab for \p assetPath.
  EmbeddedSvgTab* findTab(std::string_view assetPath);

  /// Closes the tab for \p assetPath if open.
  void closeTab(std::string_view assetPath);

  /// Renders all open SVG tabs docked into \p centerDockId and removes closed tabs.
  void renderTabs(EditorModel& model, ImGuiID centerDockId,
                  const SvgPreviewTextureUploader& textureUploader = {});

  /// Shared Donner SVG preview cache used by both 3D scene SVG cards and Assets thumbnails.
  SvgPreviewCache& previewCache() { return previewCache_; }
  /// Const access to the shared preview cache.
  const SvgPreviewCache& previewCache() const { return previewCache_; }

  /// Number of currently open SVG editor tabs.
  size_t openTabCount() const { return tabs_.size(); }

  /// Returns all open tabs in tab order.
  const std::vector<std::unique_ptr<EmbeddedSvgTab>>& tabs() const { return tabs_; }

private:
  SvgPreviewCache previewCache_;
  std::vector<std::unique_ptr<EmbeddedSvgTab>> tabs_;
};

}  // namespace donner::engine
