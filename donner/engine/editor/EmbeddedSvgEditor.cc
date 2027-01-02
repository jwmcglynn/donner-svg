#define IMGUI_DEFINE_MATH_OPERATORS
#include "donner/engine/editor/EmbeddedSvgEditor.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

#include "donner/base/ParseWarningSink.h"
#include "donner/editor/EditorTheme.h"
#include "donner/editor/ImGuiInternalIncludes.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::engine {

namespace {

SvgPreviewBitmap PackRendererBitmap(const svg::RendererBitmap& bitmap, uint64_t revision) {
  SvgPreviewBitmap out;
  if (bitmap.empty()) {
    return out;
  }
  out.width = bitmap.dimensions.x;
  out.height = bitmap.dimensions.y;
  out.revision = revision;
  const size_t dstRowBytes = static_cast<size_t>(out.width) * 4u;
  out.rgbaPixels.resize(dstRowBytes * static_cast<size_t>(out.height));
  for (int y = 0; y < out.height; ++y) {
    std::memcpy(out.rgbaPixels.data() + static_cast<size_t>(y) * dstRowBytes,
                bitmap.pixels.data() + static_cast<size_t>(y) * bitmap.rowBytes, dstRowBytes);
  }
  return out;
}

}  // namespace

EditorStatus SvgPreviewCache::updateFromSvgBytes(std::string_view assetPath,
                                                 std::string_view svgBytes, int targetSizePx) {
  if (assetPath.empty()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "SVG asset path is empty"});
  }
  ParseWarningSink warnings;
  svg::parser::SVGParser::Options options;
  options.runScripts = false;
  ParseResult<svg::SVGDocument> parsed =
      svg::parser::SVGParser::ParseSVG(svgBytes, warnings, options);
  if (parsed.hasError()) {
    return Unexpected(EditorError{EditorErrorCode::ParseError,
                                  "Failed to parse SVG: " + parsed.error().reason.str()});
  }
  return updateFromDocument(assetPath, parsed.result(), targetSizePx);
}

EditorStatus SvgPreviewCache::updateFromDocument(std::string_view assetPath,
                                                 svg::SVGDocument& document, int targetSizePx) {
  const int sizePx = std::clamp(targetSizePx, 32, 1024);
  document.setCanvasSize(sizePx, sizePx);
  renderer_.draw(document);
  const svg::RendererBitmap snap = renderer_.takeSnapshot();
  if (snap.empty()) {
    return Unexpected(
        EditorError{EditorErrorCode::InvalidState, "Donner produced empty SVG bitmap"});
  }
  entries_[std::string(assetPath)] = PackRendererBitmap(snap, nextRevision_++);
  return {};
}

void SvgPreviewCache::ensureLoaded(const EditorProject& project, std::string_view assetPath,
                                   int targetSizePx) {
  if (entries_.find(assetPath) != entries_.end()) {
    return;
  }
  auto bytes = project.readAssetBytes(assetPath);
  if (bytes.has_value()) {
    (void)updateFromSvgBytes(assetPath, *bytes, targetSizePx);
  }
}

RgbaImageView SvgPreviewCache::lookup(std::string_view assetPath) const {
  const auto it = entries_.find(assetPath);
  if (it == entries_.end()) {
    return {};
  }
  return it->second.view();
}

uint64_t SvgPreviewCache::revision(std::string_view assetPath) const {
  const auto it = entries_.find(assetPath);
  return it != entries_.end() ? it->second.revision : 0u;
}

EmbeddedSvgTab::EmbeddedSvgTab(std::string assetPath)
    : assetPath_(std::move(assetPath)), syncController_("") {
  textEditor_.setLanguageDefinition(donner::editor::TextEditor::LanguageDefinition::SVG());
}

std::string EmbeddedSvgTab::windowTitle() const {
  const std::string filename = std::filesystem::path(assetPath_).filename().string();
  return "SVG: " + filename + (isDirty() ? "*" : "") + "###svg_tab_" + assetPath_;
}

EditorStatus EmbeddedSvgTab::load(std::string_view svgBytes, SvgPreviewCache& cache) {
  if (!app_.loadFromString(svgBytes)) {
    return Unexpected(
        EditorError{EditorErrorCode::ParseError, "Donner EditorApp failed to parse SVG asset"});
  }
  const std::string source(app_.document().sourceText());
  app_.setCleanSourceText(source);
  textEditor_.setText(source);
  syncController_.resetForLoadedDocument(source);
  lastRenderedVersion_ = 0;
  requestFocus_ = true;
  refreshPreviewAndLayers(cache);
  return {};
}

void EmbeddedSvgTab::refreshPreviewAndLayers(SvgPreviewCache& cache) {
  if (!app_.hasDocument()) {
    return;
  }
  svg::SVGDocument& doc = app_.document().document();
  doc.setCanvasSize(320, 320);
  canvasRenderer_.draw(doc);
  const svg::RendererBitmap snap = canvasRenderer_.takeSnapshot();
  if (!snap.empty()) {
    canvasPreview_ = PackRendererBitmap(snap, canvasPreview_.revision + 1u);
  }
  (void)cache.updateFromDocument(assetPath_, doc, 192);
  layersPanel_.refreshSnapshot(app_, nullptr,
                               donner::editor::LayersPanel::ThumbnailRefreshMode::SwatchesOnly);
  lastRenderedVersion_ = app_.document().sourceVersion();
}

EditorStatus EmbeddedSvgTab::applyDomAttributeEdit(svg::SVGElement element, std::string attrName,
                                                   std::string value, SvgPreviewCache& cache) {
  if (!app_.hasDocument()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No SVG document loaded"});
  }
  app_.applyMutation(donner::editor::EditorCommand::SetAttributeCommand(
      element, std::move(attrName), std::move(value)));
  app_.flushFrame();
  syncController_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  refreshPreviewAndLayers(cache);
  return {};
}

EditorStatus EmbeddedSvgTab::applySourceTextEdit(std::string_view newSvgSource,
                                                 SvgPreviewCache& cache) {
  if (!app_.hasDocument()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No SVG document loaded"});
  }
  textEditor_.setText(newSvgSource, /*preserveScroll=*/true);
  syncController_.handleTextEdits(app_, textEditor_, 1.0f);
  syncController_.flushPendingTextEdits(app_, textEditor_);
  app_.flushFrame();
  app_.syncDirtyFromSource(textEditor_.getText());
  refreshPreviewAndLayers(cache);
  return {};
}

bool EmbeddedSvgTab::undo(SvgPreviewCache& cache) {
  if (!app_.hasDocument() || !app_.canUndo()) {
    return false;
  }
  const bool applied = app_.applyHistoryAction(
      /*undo=*/true, app_.document().hasDrafts(),
      [&]() { syncController_.flushPendingTextEdits(app_, textEditor_); });
  if (applied) {
    app_.flushFrame();
    syncController_.applyPendingWritebacks(app_, selectTool_, textEditor_);
    refreshPreviewAndLayers(cache);
  }
  return applied;
}

bool EmbeddedSvgTab::redo(SvgPreviewCache& cache) {
  if (!app_.hasDocument() || !app_.canRedo()) {
    return false;
  }
  const bool applied = app_.applyHistoryAction(
      /*undo=*/false, app_.document().hasDrafts(),
      [&]() { syncController_.flushPendingTextEdits(app_, textEditor_); });
  if (applied) {
    app_.flushFrame();
    syncController_.applyPendingWritebacks(app_, selectTool_, textEditor_);
    refreshPreviewAndLayers(cache);
  }
  return applied;
}

EditorStatus EmbeddedSvgTab::saveToProject(EditorModel& model, SvgPreviewCache& cache) {
  if (model.project() == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No open project"});
  }
  if (!app_.hasDocument()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No SVG document loaded"});
  }
  syncController_.flushPendingTextEdits(app_, textEditor_);
  app_.flushFrame();
  const std::string source(app_.document().sourceText());
  if (EditorStatus status = model.project()->writeAssetBytes(assetPath_, source);
      !status.has_value()) {
    return status;
  }
  app_.setCleanSourceText(source);
  refreshPreviewAndLayers(cache);
  model.logInfo("SVG Editor", "Saved " + assetPath_);
  return {};
}

std::string EmbeddedSvgTab::currentSourceText() const {
  return app_.hasDocument() ? std::string(app_.document().sourceText()) : std::string();
}

void EmbeddedSvgTab::render(EditorModel& model, SvgPreviewCache& cache, ImGuiID centerDockId,
                            const SvgPreviewTextureUploader& textureUploader) {
  if (!open_) {
    return;
  }
  if (!dockedOnce_) {
    if (centerDockId != 0) {
      ImGui::SetNextWindowDockID(centerDockId, ImGuiCond_FirstUseEver);
    } else {
      ImGui::SetNextWindowSize(ImVec2(960.0f, 640.0f), ImGuiCond_FirstUseEver);
    }
    dockedOnce_ = true;
  }
  if (requestFocus_) {
    ImGui::SetNextWindowFocus();
    requestFocus_ = false;
  }

  const std::string title = windowTitle();
  if (!ImGui::Begin(title.c_str(), &open_)) {
    ImGui::End();
    return;
  }

  const auto& theme = donner::editor::EditorTheme::Active();
  if (ImGui::SmallButton(isDirty() ? "Save SVG*" : "Save SVG")) {
    (void)saveToProject(model, cache);
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!app_.canUndo());
  if (ImGui::SmallButton("Undo")) {
    (void)undo(cache);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!app_.canRedo());
  if (ImGui::SmallButton("Redo")) {
    (void)redo(cache);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::SmallButton("-")) {
    zoom_ = std::max(0.25f, zoom_ * 0.8f);
  }
  ImGui::SameLine();
  ImGui::Text("%d%%", static_cast<int>(std::lround(zoom_ * 100.0f)));
  ImGui::SameLine();
  if (ImGui::SmallButton("+")) {
    zoom_ = std::min(4.0f, zoom_ * 1.25f);
  }
  ImGui::SameLine();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme.accentDefault),
                     "Live-linked to Scene (%s)", assetPath_.c_str());

  ImGui::Separator();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float layersW = std::max(130.0f, avail.x * 0.22f);
  const float sourceW = std::max(180.0f, avail.x * 0.36f);
  const float canvasW = std::max(140.0f, avail.x - layersW - sourceW - 16.0f);

  ImGui::BeginChild("##SvgLayers", ImVec2(layersW, 0.0f), true);
  ImGui::TextDisabled("SVG Layers");
  ImGui::Separator();
  layersPanel_.render(&app_);
  ImGui::EndChild();

  ImGui::SameLine();

  ImGui::BeginChild("##SvgCanvas", ImVec2(canvasW, 0.0f), true);
  const ImVec2 canvasAvail = ImGui::GetContentRegionAvail();
  const float drawSide = std::max(64.0f, std::min(canvasAvail.x, canvasAvail.y) * 0.86f * zoom_);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 pad((canvasAvail.x - drawSide) * 0.5f, (canvasAvail.y - drawSide) * 0.5f);
  const ImVec2 imgMin(origin.x + std::max(4.0f, pad.x), origin.y + std::max(4.0f, pad.y));
  const ImVec2 imgMax(imgMin.x + drawSide, imgMin.y + drawSide);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(imgMin, imgMax, theme.surfaceSunken, theme.radiusControl);
  constexpr float kCheck = 12.0f;
  for (float y = imgMin.y; y < imgMax.y; y += kCheck) {
    for (float x = imgMin.x; x < imgMax.x; x += kCheck) {
      const int cx = static_cast<int>((x - imgMin.x) / kCheck);
      const int cy = static_cast<int>((y - imgMin.y) / kCheck);
      if (((cx + cy) & 1) == 0) {
        dl->AddRectFilled(ImVec2(x, y),
                          ImVec2(std::min(x + kCheck, imgMax.x), std::min(y + kCheck, imgMax.y)),
                          IM_COL32(34, 38, 44, 255));
      }
    }
  }
  if (textureUploader && canvasPreview_.view().valid()) {
    const ImTextureID tex =
        textureUploader("svg_tab_" + assetPath_, canvasPreview_.view(), canvasPreview_.revision);
    if (tex != 0) {
      dl->AddImage(tex, imgMin, imgMax);
    }
  }
  dl->AddRect(imgMin, imgMax, theme.borderStrong, theme.radiusControl);
  ImGui::EndChild();

  ImGui::SameLine();

  ImGui::BeginChild("##SvgSource", ImVec2(0.0f, 0.0f), true);
  ImGui::TextDisabled("SVG Source (DOM-Synced)");
  ImGui::Separator();
  textEditor_.render("##EmbeddedSvgTextEditor", ImGui::GetContentRegionAvail());
  ImGui::EndChild();

  syncController_.handleTextEdits(app_, textEditor_, ImGui::GetIO().DeltaTime);
  if (app_.flushFrame() || app_.document().sourceVersion() != lastRenderedVersion_) {
    syncController_.applyPendingWritebacks(app_, selectTool_, textEditor_);
    refreshPreviewAndLayers(cache);
  }

  ImGui::End();
}

EditorResult<EmbeddedSvgTab*> EmbeddedSvgEditorManager::openSvgAsset(EditorModel& model,
                                                                     std::string_view assetPath) {
  if (EmbeddedSvgTab* existing = findTab(assetPath)) {
    return existing;
  }
  if (model.project() == nullptr) {
    return Unexpected(EditorError{EditorErrorCode::InvalidState, "No open project"});
  }
  auto bytes = model.project()->readAssetBytes(assetPath);
  if (!bytes.has_value()) {
    return Unexpected(std::move(bytes).error());
  }
  auto tab = std::make_unique<EmbeddedSvgTab>(std::string(assetPath));
  if (EditorStatus status = tab->load(*bytes, previewCache_); !status.has_value()) {
    return Unexpected(std::move(status).error());
  }
  EmbeddedSvgTab* raw = tab.get();
  tabs_.push_back(std::move(tab));
  model.logInfo("SVG Editor", "Opened embedded SVG tab for " + std::string(assetPath));
  return raw;
}

EmbeddedSvgTab* EmbeddedSvgEditorManager::findTab(std::string_view assetPath) {
  for (const auto& tab : tabs_) {
    if (tab->assetPath() == assetPath) {
      return tab.get();
    }
  }
  return nullptr;
}

void EmbeddedSvgEditorManager::closeTab(std::string_view assetPath) {
  tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(),
                             [&](const auto& tab) { return tab->assetPath() == assetPath; }),
              tabs_.end());
}

void EmbeddedSvgEditorManager::renderTabs(EditorModel& model, ImGuiID centerDockId,
                                          const SvgPreviewTextureUploader& textureUploader) {
  for (const auto& tab : tabs_) {
    tab->render(model, previewCache_, centerDockId, textureUploader);
  }
  tabs_.erase(
      std::remove_if(tabs_.begin(), tabs_.end(), [](const auto& tab) { return !tab->isOpen(); }),
      tabs_.end());
}

}  // namespace donner::engine
